/*
 * hw.c - Xiaomi Pad 5 Pro elish (SM8250) Adreno 650 Hardware Engine
 *
 * A650 hardware engine for the Elish SM8250/Kona platform. The shared Topaz GPU
 * architecture is adapted to Elish MMIO, firmware, SMMU handoff, and power ownership.
 * Device-side register/firmware compatibility still requires Elish validation.
 */
#include "adreno650.h"
#include "a650_llcc.h"

/* SM8250/Kona MMIO bases; Elish-specific reserved-memory values are bound below. */
#define PA_GCC            0x00100000ULL
#define SZ_GCC            0x001F5000UL
#define PA_KGSL           0x03D00000ULL
#define SZ_KGSL           0x00040000UL
#define PA_RSCC           0x03DE0000ULL /* SM8250 sm8250.dtsi rscc@3de0000 */
#define SZ_RSCC           0x00010000UL
#define PA_GMU_CORE       0x03D6A000ULL /* SM8250 sm8250.dtsi gmu@3d6a000 */
#define SZ_GMU_CORE       0x00030000UL
#define PA_GPUCC          0x03D90000ULL /* SM8250 gpucc@3d90000 */
#define SZ_GPUCC          0x00009000UL
#define PA_CX_MISC        0x03D9E000ULL
#define SZ_CX_MISC        0x00001000UL
#define PA_KGSL_SMMU      0x03DA0000ULL /* SM8250 adreno_smmu@3da0000 */
#define SZ_KGSL_SMMU      0x00020000UL
#define PA_GPU_QTB        0x03DE8000ULL
#define SZ_GPU_QTB        0x00001000UL
#define PA_GMU_PDC        0x0B290000ULL /* SM8250 platform GMU PDC mapping */
#define SZ_GMU_PDC        0x00010000UL
#define PA_APPS_RSC_DRV2  0x18220000ULL /* SM8250 sm8250.dtsi apps_rsc drv-2 */
#define SZ_APPS_RSC_DRV2  0x00010000UL
#define PA_CMD_DB         0x80860000ULL /* SM8250 AOP CMD DB aperture; Elish firmware mapping must remain authoritative. */
#define SZ_CMD_DB         0x00020000UL
#define PA_ZAP_REGION     0x8681A000ULL /* SM8250 sm8250.dtsi gpu_mem@8681a000 (0x2000) */
#define SZ_ZAP_REGION     0x00002000UL
#define PA_TSENS2         0x0C263000ULL /* SM8250 TSENS0 (gpuss-0-usr = sensor 15) */
#define SZ_TSENS2         0x00001000UL
#define PA_GICD           0x17A00000ULL /* SM8250 KonaPkg GIC Distributor */
#define SZ_GICD           0x00008000UL
#define A650_GIC_INTID_GPU  0x14Cu      /* GIC_SPI 300 -> INTID 332 */
#define A650_GIC_INTID_MDSS 0x073u      /* GIC_SPI 83  -> INTID 115 */

/* Qualcomm Adreno SMMU-500 hardware PRR (Partially Resident Resource) registers
 * Verified against mainline Linux drivers/iommu/arm/arm-smmu/arm-smmu.h + arm-smmu-qcom.c */
#define ARM_SMMU_GFX_PRR_CFG_LADDR 0x6008U
#define ARM_SMMU_GFX_PRR_CFG_UADDR 0x600CU
#define ARM_SMMU_CB_ACTLR_PRR      (1u << 5)

/* GCC / GPUCC / GMU / RSCC / PDC / KGSL register offsets (SM8250 / Kona) */
#define GCC_GPLL0_MODE             0x00000U
#define GCC_APCS_CLK_BR_ENA_VOTE   0x52000U
#define GCC_APCS_GPLL_ENA_VOTE     0x52018U
#define GCC_GPU_BCR                0x71000U
#define GCC_GPU_CFG_AHB_CBCR       0x71004U
#define GCC_GPU_MEMNOC_GFX_CBCR    0x7100CU /* SM8250 gcc-sm8250.c */
#define GCC_GPU_SNOC_DVM_GFX_CBCR  0x71018U
#define GCC_DDRSS_GPU_AXI_CBCR     0x71154U

#define GPUCC_PLL0_BASE            0x0000U
#define GPUCC_PLL1_BASE            0x0100U  /* SM8250 gpucc-sm8250.c */
#define PLL_OFF_MODE               0x00U
#define PLL_OFF_OPMODE             0x04U
#define PLL_OFF_L_VAL              0x10U
#define PLL_OFF_ALPHA_VAL          0x14U
#define PLL_OFF_USER_CTL           0x18U
#define PLL_OFF_USER_CTL_U         0x1CU
#define PLL_OFF_CONFIG_CTL         0x20U
#define PLL_OFF_CONFIG_CTL_U       0x24U
#define PLL_OFF_CONFIG_CTL_U1      0x28U
#define PLL_OFF_TEST_CTL_U         0x30U
#define PLL_OFF_TEST_CTL_U1        0x34U
#define PLL_OFF_TEST_CTL_U2        0x38U

#define GPUCC_HLOS1_VOTE_SMMU_CBCR 0x5000U  /* SM8250 gpucc-sm8250.c */
#define GPUCC_CXO_AON_CBCR         0x1004U
#define GPUCC_DEMET_CBCR           0x1004U  /* unused on SM8250 */
#define GPUCC_GX_BCR               0x1008U
#define GPUCC_GX_GDSCR             0x100CU
#define GPUCC_GX_CFG_GDSCR         0x100CU  /* unused on SM8250 */
#define GPUCC_CX_BCR               0x1068U
#define GPUCC_CX_GDSCR             0x106CU
#define GPUCC_AHB_CBCR             0x1078U
#define GPUCC_CRC_AHB_CBCR         0x107CU
#define GPUCC_CX_GMU_CBCR          0x1098U
#define GPUCC_CXO_CBCR             0x109CU
#define GPUCC_HUB_CX_INT_CBCR      0x1088U
#define GPUCC_CX_FF_CBCR           0x108CU
#define GPUCC_MEMNOC_GFX_CBCR      0x1064U
#define GPUCC_GMU_RCG_CMD          0x1120U
#define GPUCC_HUB_AON_CBCR         0x1004U
#define GPUCC_HUB_RCG_CMD          0x1120U
#define GPUCC_FF_RCG_CMD           0x1120U
#define GPUCC_CX_GDSC_HW_CTRL      0x1540U

#define GMU_ITCM_OFF               0x03000U
#define GMU_DTCM_OFF               0x07000U
#define GMU_DTCM_VERSION_OFF       0x0AFE0U
#define GMU_ICACHE_CONFIG          0x13000U
#define GMU_DCACHE_CONFIG          0x13004U
#define GMU_SYS_BUS_CONFIG         0x1303CU
#define GMU_CM3_SYSRESET           0x14000U
#define GMU_CM3_BOOT_CONFIG        0x14004U
#define GMU_CM3_FW_BUSY            0x14068U
#define GMU_CM3_FW_INIT_RESULT     0x14070U
#define GMU_CM3_CFG                0x140B4U
#define GMU_ALWAYS_ON_CNT_L        0x14220U
#define GMU_ALWAYS_ON_CNT_H        0x14224U
#define GMU_GFX_PWR_CLK_STATUS     0x14340U
#define GMU_RPMH_HYST_CTRL         0x143A4U /* SM8250 a6xx_gmu.xml 0x1f8e9 */
#define GMU_RPMH_CTRL              0x143A0U /* SM8250 a6xx_gmu.xml 0x1f8e8 */
#define GMU_HFI_CTRL_STATUS        0x14600U
#define GMU_HFI_QTBL_INFO          0x14610U
#define GMU_HFI_QTBL_ADDR          0x14614U
#define GMU_HFI_INIT               0x14618U
#define GMU_G2H_INTR_CLEAR         0x14644U
#define GMU_G2H_INTR_INFO          0x14648U
#define GMU_G2H_INTR_MASK          0x1464CU
#define GMU_H2G_SET                0x14650U
#define GMU_GENERAL_8              0x14734U
#define GMU_GENERAL_9              0x14738U
#define GMU_GENERAL_10             0x1473CU
#define GMU_AO_HOST_INTR_CLR       0x24C10U
#define GMU_AO_HOST_INTR_STATUS    0x24C14U
#define GMU_AO_HOST_INTR_MASK      0x24C18U
#define GMU_AO_AHB_FENCE_RANGE_0   0x24C44U
#define GMU_AO_AHB_FENCE_STATUS    0x24C4CU

#define CX_MISC_TCM_RET_CNTL       0x00E4U
#define RSCC_RSC_STATUS0_DRV0      0x0010U
#define RSCC_SEQ_BUSY_DRV0         0x0404U
#define RSCC_SEQ_MEM_0_DRV0        0x0600U /* SM8250 a6xx_gmu.xml: 0x0180 * 4 */
#define PDC_GPU_ENABLE_PDC         0x4500U
#define PDC_GPU_SEQ_START_ADDR     0x4520U

#define CB0_OFF                    g_Cb0Off /* elish: firmware's bank */
static ULONG g_Cb0Off = 0x08000U; // /* SM8250 GPU SMMU CB0 @ 0x03DA8000 */
#define CB2_OFF                    g_Cb2Off
static ULONG g_Cb2Off = 0x0A000U; // /* SM8250 GPU SMMU CB2 @ 0x03DAA000 */
#define K_ATTR_PTE_NG              0x0000000000000800ULL /* ARM_LPAE_PTE_nG (ASID-tagged TTBR0 user PTEs) */
#define K_ATTR_SQE_RX              0x0000000000000EC3ULL /* RO+X NC OSH nG=1 */
#define K_ATTR_GPU_RW              0x0060000000000E43ULL /* RW+NX NC OSH nG=1 */
#define K_ATTR_GPU_RO              0x0060000000000EC3ULL /* RO+NX NC OSH nG=1 */
#define K_ATTR_GPU_RW_WB           0x0060000000000F47ULL /* RW+NX WBWA ISH nG=1 (MAIR1=0xFF) */
#define K_ATTR_GPU_RO_WB           0x0060000000000FC7ULL /* RO+NX WBWA ISH nG=1 (MAIR1=0xFF) */
#define K_ATTR_SQE_RX_GLOBAL       (K_ATTR_SQE_RX & ~K_ATTR_PTE_NG) /* TTBR1 global RO+X */
#define K_ATTR_GPU_RW_GLOBAL       (K_ATTR_GPU_RW & ~K_ATTR_PTE_NG) /* TTBR1 global RW+NX */

#define KGSL_RING_DWORDS           8192U
#define KGSL_RING_MASK             (KGSL_RING_DWORDS - 1U)
#define MEMPTRS_RING_DW            16U /* 64-byte stride per ring inside MEMPTRS page */
#define MEMPTRS_OFF_RPTR           0U  /* dword idx (+0x00) */
#define MEMPTRS_OFF_BV_RPTR        2U  /* (+0x08) */
#define MEMPTRS_OFF_FENCE_BR       4U  /* (+0x10) */
#define MEMPTRS_OFF_FENCE_BV       6U  /* (+0x18) */
#define MEMPTRS_OFF_TTBR0_LO       8U  /* (+0x20) [8]=TTBR0_LO [9]=TTBR0_HI [10]=CTX_SEQNO */
#define MEMPTRS_RING(r)            ((r) * MEMPTRS_RING_DW)

/* Hardware globals guarded by g_HwLock (lock order: g_HwLock -> g_DcvsLock -> g_TlbLock) */
static KMUTEX g_HwLock;
static KMUTEX g_DcvsLock; /* Dedicated GMU HFI DCVS/thermal mutex (mainline msm_gpu_devfreq df->lock) */
static KMUTEX g_TlbLock;
static volatile LONG g_TlbFlushPending = 0;
static BOOLEAN g_HwReady = FALSE;
static BOOLEAN g_HwWedged = FALSE;
static BOOLEAN g_Cb0Active = FALSE;
static BOOLEAN g_Cb2Active = FALSE;
static BOOLEAN g_OobHeld = FALSE;
static BOOLEAN g_ZapLoaded = FALSE;
static BOOLEAN g_CpHalted = FALSE;
static BOOLEAN g_Cb0SafeFree = TRUE;
static BOOLEAN g_SplitPagetables = TRUE;
static volatile LONG g_QueueGeneration;
static ULONG g_ActiveRings = 1u; /* 4 when split TTBR1 + preempt records active, else 1 */
/* Deadline (QPC) until which the GPU is kept at its highest stock OPP (670 MHz on SM8250-AC)
 * because the display scan-copy path is actively blitting frames. Refreshed by HwScanCopy. */
static volatile LONG64 g_ScBoostUntilQpc = 0;
static BOOLEAN g_PreemptSelfTestFailed = FALSE;
static ULONGLONG g_KernVaBase = A650_TTBR1_BASE;
static ULONGLONG g_ActiveTtbr0Pa = 0ULL;
static USHORT g_ActiveAsid = 0u;
static ULONG g_FaultCount = 0;
static volatile LONG g_SuspendCount = 0;
static A650_FAULT_INFO g_LastFaultInfo;
static ULONG g_RingWptr[A650_NR_RINGS];
static BOOLEAN g_RingRestoreWptr[A650_NR_RINGS];
static ULONG g_RingSubmittedFence[A650_NR_RINGS];
static ULONGLONG g_RingTtbr0Pa[A650_NR_RINGS];
static USHORT g_RingAsid[A650_NR_RINGS];
static ULONG g_RingCtxSeqno[A650_NR_RINGS];
static ULONG g_RingLastPreemptGen[A650_NR_RINGS];
#define A650_FENCE_RING_SLOTS 4096u
#define A650_FENCE_RING_MASK  (A650_FENCE_RING_SLOTS - 1u)
/* Publish the tag and ring atomically. A concurrent slot reuse must
 * never pair an old fence with a new ring's completion counter. */
static LONG64 g_FenceRingTab[A650_FENCE_RING_SLOTS];
static volatile ULONG g_CurRing = 0u;
static volatile ULONG g_NextRing = 0u;
static volatile ULONG g_CurRingEntryRptr = 0u;
static volatile ULONG g_CurRingEntryDone = 0u;
static volatile ULONG g_CurRingEntryMinDw = A650_PREEMPT_MIN_DW_SMMU;
static volatile BOOLEAN g_CurRingNeedProgress = FALSE;
static volatile LONG g_PreemptState = A650_PREEMPT_NONE;
static volatile LONGLONG g_PreemptTriggerQpc = 0;
static volatile LONG g_PreemptCount = 0;
static volatile LONG g_PreemptStopFixups = 0;
static volatile LONG g_PreemptBvDeferCount = 0;
static volatile LONG g_PreemptFaults = 0;
static volatile LONG g_ErrIrqCount = 0;
static volatile ULONG g_PendingErrStatus = 0u;
static ULONG g_NextFence = 3;
static volatile LONG g_LastSubmittedFence = 0;

static volatile UCHAR * g_CmdDb = NULL;
static volatile UCHAR * g_Rsc = NULL;
static volatile UCHAR * g_Gcc = NULL;
static volatile UCHAR * g_Gpucc = NULL;
static volatile UCHAR * g_CxMisc = NULL;
static volatile UCHAR * g_Rscc = NULL;
static volatile UCHAR * g_Pdc = NULL;
static BOOLEAN ElishFindSmmuBanks(VOID);
static volatile UCHAR * g_Smmu = NULL;
static volatile UCHAR * g_Gmu = NULL;
static volatile UCHAR * g_Kgsl = NULL;
static volatile UCHAR * g_Tsens2 = NULL;
static volatile UCHAR * g_Gicd = NULL;
static volatile UCHAR * g_Llcc0 = NULL;
static volatile UCHAR * g_LlccBcast = NULL;
static volatile UCHAR * g_LlccBcastAnd = NULL;
static BOOLEAN          g_LlccGpuActive = FALSE;
static BOOLEAN          g_LlccHtwActive = FALSE;

/* Persistent zero-filled 4 KiB PRR page (< 36-bit PA) for sparse NULL / unbacked tiles */
static PVOID            g_PrrPageVa = NULL;
static ULONGLONG        g_PrrPagePa = 0ULL;
static BOOLEAN          g_PrrHwActive = FALSE;

/* System GPU pools (<64 GB MmNonCached) */
static PVOID             g_GmuPoolVa = NULL;
static ULONGLONG         g_GmuPoolPa = 0;
static volatile ULONG *  g_SysPoolVa = NULL; /* 36 pages: 4x8 rings + memptrs + pwrup + scratch + postamble */
static ULONGLONG         g_SysPoolPa = 0;
static PVOID             g_SqePoolVa = NULL; /* 19 pages */
static ULONGLONG         g_SqePoolPa = 0;
static volatile ULONG *  g_RingVa[A650_NR_RINGS];
static volatile ULONG *  g_MemptrsVa = NULL;
static volatile ULONG *  g_PwrupVa = NULL;
static volatile ULONG *  g_PostambleVa = NULL;
static ULONG             g_PostambleLen = 0u;
static volatile ULONG *  g_HfiVa = NULL;
static A650_CP_SMMU_INFO *g_PreemptSmmuVa = NULL;
static ULONGLONG         g_PreemptSmmuPa = 0;
static PMDL              g_PreemptRecMdl[A650_NR_RINGS];
static A650_PREEMPT_RECORD *g_PreemptRecVa[A650_NR_RINGS];
static A650_SCHED_STATE  g_Sched;
static ULONG             g_HfiSeq = 8u;
static BOOLEAN           g_IfpcEnabled = FALSE;
static volatile LONG     g_CurrentFState = 0;
static volatile LONGLONG g_CurrentFreqHz = (LONGLONG)A650_MAX_FREQ_HZ;
/* Runtime-configurable GPU clock ceiling (Parameters\GpuMaxClockMHz).
 * g_GpuMaxOpp indexes the SM8250 OPP table (7 = 670, 8 = 845, 9 = 940 MHz). */
static volatile LONG     g_GpuMaxOpp = 7;
static volatile LONGLONG g_GpuMaxFreqHz = (LONGLONG)A650_MAX_FREQ_HZ;
typedef struct _A650_FENCE_WAITER {
    LIST_ENTRY Link;
    KEVENT     Event;
    ULONG      TargetFence;
} A650_FENCE_WAITER;

static KSPIN_LOCK        g_FenceWaiterLock;
static LIST_ENTRY        g_FenceWaiterList;
#if ELISH_PORT
/* ROOT\ELISHGPU has no translated IRQ resource. Poll the coherent fence
 * page on demand, sharing one timer across all blocking waiters. Both the
 * timer pointer and the armed state are protected by g_FenceWaiterLock. */
static PEX_TIMER         g_FencePollTimer;
static BOOLEAN           g_FencePollArmed;
static EXT_CALLBACK      HwFencePoll;
static volatile LONG     g_PollSignals;
#endif
static BOOLEAN           g_FenceEventInit = FALSE;
static KEVENT            g_DcvsStopEvent;
static KEVENT            g_DcvsWakeEvent;
static volatile LONG     g_DcvsWakeBoostPending = 0;
static BOOLEAN           g_DcvsStopInit = FALSE;
static PETHREAD          g_DcvsThread = NULL;
static volatile LONG     g_HwLowPower = 0;
static volatile LONG     g_HwDcvsParked = 1;
static volatile LONG     g_IrqCount = 0;
static volatile LONG     g_IsrEntries = 0;
static volatile LONG     g_FenceIrqCount = 0;
static volatile LONG     g_FenceWaiters = 0;
static volatile LONG     g_FenceIrqArmed = 0;
static volatile LONG     g_FenceIrqArmCount = 0;
static ULONG             g_LastCheckedIrqCount = 0;
static ULONG             g_IrqStuckPendingStreak = 0;
static volatile ULONG    g_LastRbbmFault = 0;

#define GMU_POOL_PAGES     128u
#define SYS_POOL_PAGES     36u /* 32 (4 rings) + 1 memptrs + 1 pwrup + 1 scratch + 1 postamble */
#define SQE_POOL_PAGES     19u
#define PREEMPT_SMMU_PAGES A650_NR_RINGS
#define PREEMPT_REC_PAGES  (A650_PREEMPT_RECORD_SIZE / PAGE_SIZE) /* 1048 pages (4192 KiB) per ring */

/* Dynamic 3-level 4 KiB page tables for CB0:
 * - TTBR1 (Kernel global SQE/RING/MEMPTRS/PWRUP/SCRATCH/PREEMPT): 1 L1 + 1 L2 + 1 L3 = 12 KiB
 * - TTBR0 (Per-process isolated A650_AS): up to 64 GiB private VA per process, lazily allocated */
#define CB0_L1_SLOTS     64u
#define A650_AS_L1_SLOTS 64u

typedef struct _A650_L2_TABLE {
    volatile ULONGLONG *Va;
    ULONGLONG           Pa;
    volatile ULONGLONG *L3Va[512];
    ULONGLONG           L3Pa[512];
} A650_L2_TABLE;

/* Reusable GPU VA interval allocator */
typedef struct _VA_NODE {
    struct _VA_NODE *Next;
    ULONGLONG        Start;
    ULONGLONG        End;
} VA_NODE;

struct _A650_AS {
    volatile LONG        Refs;
    USHORT               Asid;
    BOOLEAN              OwnsAsid;
    UCHAR                Reserved0;
    ULONG                CtxSeqno;
    volatile ULONG       LastSubmitFence;
    volatile ULONG       LastRingFence[A650_NR_RINGS];
    PVOID                ProcessTag;
    KMUTEX               Lock;
    volatile ULONGLONG  *L1Va;
    ULONGLONG            L1Pa;
    A650_L2_TABLE       *L2[A650_AS_L1_SLOTS];
    VA_NODE             *VaFreeHead;
    ULONGLONG            MappedBytes;
    ULONGLONG            VaEnd;
};

/* Unified 16-bit SMMU CB0 ASID allocator: prefers 16..255 (primary pool) and overflows into 256..1279 */
#define A650_EXT_ASID_BASE  256u
#define A650_EXT_ASID_WORDS 16u /* 1024 extended 16-bit ASIDs (256..1279) */
static A650_ASID_POOL g_HwAsidPool;
static ULONGLONG      g_HwExtAsidBitmap[A650_EXT_ASID_WORDS];
static KSPIN_LOCK     g_HwAsidLock;
static BOOLEAN        g_HwAsidPoolInit = FALSE;
static volatile LONG  g_HwNextCtxSeqno = 0;

/* Kernel TTBR1 global page tables (SQE/RING/MEMPTRS/PWRUP/SCRATCH/PREEMPT at A650_TTBR1_BASE) */
static volatile ULONGLONG *g_Cb0KernL1Va = NULL;
static ULONGLONG           g_Cb0KernL1Pa = 0;
static A650_L2_TABLE      *g_Cb0KernL2 = NULL;

/* Default kernel/fallback TTBR0 address space (ASID 1) */
static A650_AS            *g_DefaultAs = NULL;

/* MMIO & timing helpers */
static __inline VOID DmbSy(VOID) { __dmb(_ARM64_BARRIER_SY); }
static __inline VOID DsbSy(VOID) { __dsb(_ARM64_BARRIER_SY); }

static __inline ULONG R32(volatile UCHAR * base, ULONG off)
{
    DmbSy();
    ULONG v = READ_REGISTER_ULONG((volatile ULONG *)(base + off));
    DmbSy();
    return v;
}

static __inline VOID W32(volatile UCHAR * base, ULONG off, ULONG v)
{
    DmbSy();
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), v);
    DmbSy();
}

static __inline ULONGLONG R64(volatile UCHAR * base, ULONG off)
{
    DmbSy();
    ULONGLONG v = READ_REGISTER_ULONG64((volatile ULONG64 *)(base + off));
    DmbSy();
    return v;
}

static __inline VOID W64(volatile UCHAR * base, ULONG off, ULONGLONG v)
{
    DmbSy();
    WRITE_REGISTER_ULONG64((volatile ULONG64 *)(base + off), v);
    DmbSy();
}

/* Never run the reference global SMMU initialization on elish. The separate
 * board-specific path below uses only two unused slots, with translation on. */
static BOOLEAN g_LocalRoutes;
static ULONG g_SavedS2cr[2];
static BOOLEAN g_LocalPrepared[2];
static BOOLEAN g_LocalPublished[2];

/* Use the elish SID masks with GPU on bank 0 for CP table updates and preemption.
 * Only allow this on the verified, otherwise unowned 6-SMR/5-bank block. */
static BOOLEAN ElishPrepareBank(ULONG bank)
{
    if (!g_LocalRoutes) return TRUE;
    ULONG off = bank * 4u;
    if (R32(g_Smmu, 0x800u + off) || R32(g_Smmu, 0x1000u + off) ||
        R32(g_Smmu, 0x1800u + off) || (R32(g_Smmu, 0x8000u + bank*0x1000u) & 1u)) return FALSE;
    g_SavedS2cr[bank] = R32(g_Smmu, 0xc00u + off);
    g_LocalPrepared[bank] = TRUE;
    W32(g_Smmu, 0x1000u + off, 1u << 16);
    W32(g_Smmu, 0x1800u + off, 1u);
    return ((R32(g_Smmu, 0x1000u + off) >> 16) & 3u) == 1u &&
           (R32(g_Smmu, 0x1800u + off) & 1u);
}

static BOOLEAN ElishPublishBank(ULONG bank)
{
    if (!g_LocalRoutes) return TRUE;
    ULONG off = bank * 4u;
    ULONG match = bank ? 0x84000005u : 0x84010000u;
    if (!(R32(g_Smmu, 0x8000u + bank*0x1000u) & 1u)) return FALSE;
    for (ULONG i=0; i<6; ++i) {
        ULONG smr = R32(g_Smmu, 0x800u + i*4u);
        if (i == bank && smr) return FALSE;
        if ((smr & 0x80000000u) && !((smr ^ match) & ~((smr | match) >> 16) & 0x7fffu)) return FALSE;
    }
    W32(g_Smmu, 0xc00u + off, bank);
    if ((R32(g_Smmu, 0xc00u + off) & 0x300ffu) != bank) return FALSE;
    W32(g_Smmu, 0x800u + off, match);
    g_LocalPublished[bank] = TRUE;
    ULONG got = R32(g_Smmu, 0x800u + off);
    LogPrint("hw: elish local SMR[%u]=%08x S2CR=%08x\n", bank, got, R32(g_Smmu, 0xc00u + off));
    return got == match;
}

static VOID ElishDetachBank(ULONG bank)
{
    if (!g_LocalPublished[bank]) return;
    ULONG off = bank * 4u;
    if (R32(g_Smmu, 0x800u + off) == (bank ? 0x84000005u : 0x84010000u))
        W32(g_Smmu, 0x800u + off, 0u);
    g_LocalPublished[bank] = FALSE;
}

static VOID ElishRestoreBank(ULONG bank)
{
    if (!g_LocalPrepared[bank]) return;
    ULONG off = bank * 4u;
    if (!R32(g_Smmu, 0x800u + off) && !(R32(g_Smmu, 0x8000u + bank*0x1000u) & 1u)) {
        W32(g_Smmu, 0xc00u + off, g_SavedS2cr[bank]);
        W32(g_Smmu, 0x1800u + off, 0u);
        W32(g_Smmu, 0x1000u + off, 0u);
    }
    g_LocalPrepared[bank] = FALSE;
}

static __inline VOID SmG(ULONG off, ULONG v) { if (!ELISH_PORT) W32(g_Smmu, off, v); }
static __inline ULONG KgslR32(ULONG dw) { return R32(g_Kgsl, dw * 4u); }
static __inline VOID  KgslW32(ULONG dw, ULONG v) { W32(g_Kgsl, dw * 4u, v); }
static __inline ULONG GmuDwR32Base(volatile UCHAR *gmu, ULONG dw) { return R32(gmu, (dw - 0x1A800u) * 4u); }
static __inline ULONG GmuDwR32(ULONG dw) { return GmuDwR32Base(g_Gmu, dw); }
static __inline VOID  GmuDwW32(ULONG dw, ULONG v) { W32(g_Gmu, (dw - 0x1A800u) * 4u, v); }

static VOID SleepMs(ULONG ms)
{
    LARGE_INTEGER li;
    if (ms == 0) return;
    li.QuadPart = -((LONGLONG)ms * 10000LL);
    KeDelayExecutionThread(KernelMode, FALSE, &li);
}

static VOID StallUs(ULONG us)
{
    while (us > 1000u) {
        KeStallExecutionProcessor(1000u);
        us -= 1000u;
    }
    if (us > 0u) {
        KeStallExecutionProcessor(us);
    }
}

static volatile UCHAR * MapIo(ULONGLONG pa, SIZE_T sz)
{
    PHYSICAL_ADDRESS a;
    a.QuadPart = (LONGLONG)pa;
    return (volatile UCHAR *)MmMapIoSpaceEx(a, sz, PAGE_READWRITE | PAGE_NOCACHE);
}

static VOID UnmapIo(volatile UCHAR **p, SIZE_T sz)
{
    if (*p != NULL) {
        MmUnmapIoSpace((PVOID)*p, sz);
        *p = NULL;
    }
}

static PVOID AllocContig36(SIZE_T bytes, PULONGLONG paOut)
{
    PHYSICAL_ADDRESS lo, hi, bound;
    PVOID va;
    ULONGLONG pa;

    lo.QuadPart = 0;
    hi.QuadPart = A650_SMMU_PA_LIMIT;
    bound.QuadPart = 0;
    va = MmAllocateContiguousMemorySpecifyCache(bytes, lo, hi, bound, MmNonCached);
    if (va == NULL) {
        return NULL;
    }
    pa = (ULONGLONG)MmGetPhysicalAddress(va).QuadPart;
    if ((pa & (PAGE_SIZE - 1)) != 0 || pa + bytes > (1ULL << 36)) {
        MmFreeContiguousMemorySpecifyCache(va, bytes, MmNonCached);
        return NULL;
    }
    RtlZeroMemory(va, bytes);
    *paOut = pa;
    return va;
}

/* Coherent WBWA cached <36-bit page-table allocator for SM8550 SMMU CB0 (TCR=0xB5193519 ISH WBWA).
 * Eliminates uncached DRAM page-table writes during BO map/unmap & VM_BIND; callers issue DmbSy()
 * before publishing PTEs or issuing TLBI. */
static PVOID AllocContig36Cached(SIZE_T bytes, PULONGLONG paOut)
{
    PHYSICAL_ADDRESS lo, hi, bound;
    PVOID va;
    ULONGLONG pa;

    lo.QuadPart = 0;
    hi.QuadPart = A650_SMMU_PA_LIMIT;
    bound.QuadPart = 0;
    va = MmAllocateContiguousMemorySpecifyCache(bytes, lo, hi, bound, MmCached);
    if (va == NULL) {
        return NULL;
    }
    pa = (ULONGLONG)MmGetPhysicalAddress(va).QuadPart;
    if ((pa & (PAGE_SIZE - 1)) != 0 || pa + bytes > (1ULL << 36)) {
        MmFreeContiguousMemorySpecifyCache(va, bytes, MmCached);
        return NULL;
    }
    RtlZeroMemory(va, bytes);
    *paOut = pa;
    return va;
}

static VOID FreeContig36Cached(PVOID va, SIZE_T bytes)
{
    if (va != NULL) {
        MmFreeContiguousMemorySpecifyCache(va, bytes, MmCached);
    }
}

/* PM4 helpers */
static ULONG Pm4Parity(ULONG v)
{
    return (0x9669u >> (0xFu & (v ^ (v >> 4) ^ (v >> 8) ^ (v >> 12) ^
            (v >> 16) ^ (v >> 20) ^ (v >> 24) ^ (v >> 28)))) & 1u;
}

static ULONG Pm4Type4(ULONG reg, ULONG cnt)
{
    return 0x40000000u | (cnt & 0x7Fu) | (Pm4Parity(cnt) << 7) |
           ((reg & 0x3FFFFu) << 8) | (Pm4Parity(reg) << 27);
}

static ULONG Pm4Type7(ULONG op, ULONG cnt)
{
    return 0x70000000u | (cnt & 0x7FFFu) | (Pm4Parity(cnt) << 15) |
           ((op & 0x7Fu) << 16) | (Pm4Parity(op) << 23);
}

/* SCM call with EBUSY/interrupted retry */
static BOOLEAN ScmCall64(ULONGLONG fid, ULONGLONG arginfo,
                         ULONGLONG a0, ULONGLONG a1, ULONGLONG a2, ULONGLONG a3,
                         PULONGLONG r0Out, PULONGLONG r1Out)
{
    ULONGLONG regs[8];
    ULONG busy = 0;

    regs[0] = fid; regs[1] = arginfo; regs[2] = a0; regs[3] = a1;
    regs[4] = a2;  regs[5] = a3;      regs[6] = 0;  regs[7] = 0;
    for (ULONG tries = 0; tries < 10000u; tries++) {
        A650SmcCall(regs);
        if (regs[0] == 1ULL) {
            regs[0] = 1ULL;
            continue;
        }
        if (regs[0] == (ULONGLONG)(LONGLONG)-12 && busy < 20u) {
            busy++;
            SleepMs(30u);
            regs[0] = fid; regs[1] = arginfo; regs[2] = a0; regs[3] = a1;
            regs[4] = a2;  regs[5] = a3;      regs[6] = 0;  regs[7] = 0;
            continue;
        }
        if (r0Out) *r0Out = regs[0];
        if (r1Out) *r1Out = regs[1];
        return TRUE;
    }
    if (r0Out) *r0Out = regs[0];
    if (r1Out) *r1Out = 0;
    return FALSE;
}

/* Firmware file reader */
static BOOLEAN ReadFwPair(PCWSTR p1, PCWSTR p2, PUCHAR buf, ULONG cap, PULONG outLen)
{
    PCWSTR paths[2] = { p1, p2 };
    for (ULONG idx = 0; idx < 2; idx++) {
        UNICODE_STRING u;
        OBJECT_ATTRIBUTES oa;
        IO_STATUS_BLOCK iosb;
        HANDLE hf = NULL;
        ULONG total = 0;
        LARGE_INTEGER off;

        RtlInitUnicodeString(&u, paths[idx]);
        InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        if (!NT_SUCCESS(ZwCreateFile(&hf, FILE_GENERIC_READ, &oa, &iosb, NULL,
                                     FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) {
            continue;
        }
        off.QuadPart = 0;
        while (total < cap) {
            NTSTATUS st = ZwReadFile(hf, NULL, NULL, NULL, &iosb,
                                     buf + total, cap - total, &off, NULL);
            if (st == STATUS_END_OF_FILE || iosb.Information == 0) break;
            if (!NT_SUCCESS(st)) {
                total = 0;
                break;
            }
            total += (ULONG)iosb.Information;
            off.QuadPart = (LONGLONG)total;
        }
        ZwClose(hf);
        if (total >= 16u) {
            *outLen = total;
            return TRUE;
        }
    }
    return FALSE;
}

static __inline USHORT Le16(const UCHAR *p) { return (USHORT)(p[0] | ((USHORT)p[1] << 8)); }
static __inline ULONG  Le32(const UCHAR *p)
{
    return (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24);
}

/* CMD_DB & RPMh helpers */
typedef struct _CMD_DB_ARC {
    ULONG  Addr;
    USHORT Vlvls[16];
    ULONG  NumVlvls;
} CMD_DB_ARC;

static BOOLEAN CmdDbLookupArc(PCSTR name, CMD_DB_ARC *out)
{
    RtlZeroMemory(out, sizeof(*out));
    if (g_CmdDb == NULL || g_CmdDb[4] != 0xDB || g_CmdDb[5] != 0x30 ||
        g_CmdDb[6] != 0x03 || g_CmdDb[7] != 0x0C) {
        return FALSE;
    }
    SIZE_T nlen = strlen(name);
    if (nlen > 8) nlen = 8;
    for (ULONG i = 0; i < 8u; i++) {
        const volatile UCHAR *r = g_CmdDb + 8u + 16u * i;
        USHORT slv = *(const volatile USHORT *)(r + 0);
        USHORT hOff = *(const volatile USHORT *)(r + 2);
        USHORT dOff = *(const volatile USHORT *)(r + 4);
        USHORT cnt = *(const volatile USHORT *)(r + 6);
        if (slv == 0) break;
        if (144u + hOff + 24u * cnt > SZ_CMD_DB) continue;
        const volatile UCHAR *e = g_CmdDb + 144u + hOff;
        for (ULONG j = 0; j < cnt; j++, e += 24u) {
            BOOLEAN m = TRUE;
            for (ULONG k = 0; k < 8u; k++) {
                UCHAR c = (k < nlen) ? (UCHAR)name[k] : 0;
                if (e[k] != c) { m = FALSE; break; }
            }
            if (m) {
                out->Addr = *(const volatile ULONG *)(e + 16);
                USHORT alen = *(const volatile USHORT *)(e + 20);
                USHORT aoff = *(const volatile USHORT *)(e + 22);
                ULONG absOff = 144u + dOff + aoff;
                if (alen >= 2 && absOff + alen <= SZ_CMD_DB) {
                    ULONG max16 = alen >> 1;
                    const volatile USHORT *aux = (const volatile USHORT *)(g_CmdDb + absOff);
                    if (max16 > 16) max16 = 16;
                    for (ULONG idx = 0; idx < max16; idx++) {
                        out->Vlvls[idx] = aux[idx];
                        if (idx > 0 && out->Vlvls[idx - 1] != 0 && aux[idx] == 0) break;
                        out->NumVlvls = idx + 1;
                    }
                }
                return TRUE;
            }
        }
    }
    return FALSE;
}

typedef struct {
    ULONG  Addr;
    ULONG  Unit;
    USHORT Width;
    UCHAR  Vcd;
} CMD_DB_BCM;

/* Mainline drivers/soc/qcom/cmd-db.c + a6xx_gmu.c struct bcm_db lookup */
static BOOLEAN CmdDbLookupBcm(PCSTR name, CMD_DB_BCM *out)
{
    RtlZeroMemory(out, sizeof(*out));
    if (g_CmdDb == NULL || g_CmdDb[4] != 0xDB || g_CmdDb[5] != 0x30 ||
        g_CmdDb[6] != 0x03 || g_CmdDb[7] != 0x0C) {
        return FALSE;
    }
    SIZE_T nlen = strlen(name);
    if (nlen > 8) nlen = 8;
    for (ULONG i = 0; i < 8u; i++) {
        const volatile UCHAR *r = g_CmdDb + 8u + 16u * i;
        USHORT slv = *(const volatile USHORT *)(r + 0);
        USHORT hOff = *(const volatile USHORT *)(r + 2);
        USHORT dOff = *(const volatile USHORT *)(r + 4);
        USHORT cnt = *(const volatile USHORT *)(r + 6);
        if (slv == 0) break;
        if (144u + hOff + 24u * cnt > SZ_CMD_DB) continue;
        const volatile UCHAR *e = g_CmdDb + 144u + hOff;
        for (ULONG j = 0; j < cnt; j++, e += 24u) {
            BOOLEAN m = TRUE;
            for (ULONG k = 0; k < 8u; k++) {
                UCHAR c = (k < nlen) ? (UCHAR)name[k] : 0;
                if (e[k] != c) { m = FALSE; break; }
            }
            if (m) {
                out->Addr = *(const volatile ULONG *)(e + 16);
                USHORT alen = *(const volatile USHORT *)(e + 20);
                USHORT aoff = *(const volatile USHORT *)(e + 22);
                ULONG absOff = 144u + dOff + aoff;
                if (alen >= 8u && absOff + 8u <= SZ_CMD_DB) {
                    const volatile UCHAR *aux = g_CmdDb + absOff;
                    out->Unit  = *(const volatile ULONG *)(aux + 0);
                    out->Width = *(const volatile USHORT *)(aux + 4);
                    out->Vcd   = *(const volatile UCHAR *)(aux + 6);
                }
                return TRUE;
            }
        }
    }
    return FALSE;
}

static ULONG FindArcIdx(const CMD_DB_ARC *arc, USHORT minVlvl)
{
    for (ULONG i = 0; i < arc->NumVlvls; i++) {
        if (arc->Vlvls[i] >= minVlvl) return i;
    }
    for (LONG i = (LONG)arc->NumVlvls - 1; i >= 0; i--) {
        if (arc->Vlvls[i] != 0) return (ULONG)i;
    }
    return 0;
}

#define RSC_TCS_OFF 0xD00U
static BOOLEAN WaitTcs(ULONG off, ULONG mask, ULONG want, ULONG maxMs)
{
    for (ULONG us = 0; us < 200u; us++) {
        if ((R32(g_Rsc, off) & mask) == want) return TRUE;
        KeStallExecutionProcessor(1u);
    }
    for (ULONG ms = 0; ms < maxMs; ms++) {
        SleepMs(1u);
        if ((R32(g_Rsc, off) & mask) == want) return TRUE;
    }
    return (R32(g_Rsc, off) & mask) == want;
}

static BOOLEAN RpmhWriteTcs0(ULONG addr, ULONG data)
{
    ULONG svIrqEn, svCmdEn, svMsg[4], svAddr[4], svData[4], en;
    BOOLEAN ok, idle;

    if (g_Rsc == NULL || addr == 0) return FALSE;
    if (!WaitTcs(RSC_TCS_OFF + 0x28u, 1u, 1u, 10u)) return FALSE;

    svIrqEn = R32(g_Rsc, RSC_TCS_OFF + 0x00u);
    svCmdEn = R32(g_Rsc, RSC_TCS_OFF + 0x2Cu);
    for (ULONG i = 0; i < 4u; i++) {
        svMsg[i]  = R32(g_Rsc, RSC_TCS_OFF + 0x34u + 24u * i);
        svAddr[i] = R32(g_Rsc, RSC_TCS_OFF + 0x38u + 24u * i);
        svData[i] = R32(g_Rsc, RSC_TCS_OFF + 0x3Cu + 24u * i);
    }
    W32(g_Rsc, RSC_TCS_OFF + 0x08u, 1u);
    if ((svIrqEn & 1u) == 0u) W32(g_Rsc, RSC_TCS_OFF + 0x00u, svIrqEn | 1u);
    W32(g_Rsc, RSC_TCS_OFF + 0x2Cu, 0u);
    W32(g_Rsc, RSC_TCS_OFF + 0x34u, 8u | 0x100u | 0x10000u);
    W32(g_Rsc, RSC_TCS_OFF + 0x38u, addr);
    W32(g_Rsc, RSC_TCS_OFF + 0x3Cu, data);
    W32(g_Rsc, RSC_TCS_OFF + 0x2Cu, 1u);

    en = R32(g_Rsc, RSC_TCS_OFF + 0x24u);
    en &= ~(1u << 24); W32(g_Rsc, RSC_TCS_OFF + 0x24u, en); (void)R32(g_Rsc, RSC_TCS_OFF + 0x24u);
    en &= ~(1u << 16); W32(g_Rsc, RSC_TCS_OFF + 0x24u, en); (void)R32(g_Rsc, RSC_TCS_OFF + 0x24u);
    en |= (1u << 16);  W32(g_Rsc, RSC_TCS_OFF + 0x24u, en); (void)R32(g_Rsc, RSC_TCS_OFF + 0x24u);
    en |= (1u << 24);  W32(g_Rsc, RSC_TCS_OFF + 0x24u, en);

    ok = WaitTcs(RSC_TCS_OFF + 0x04u, 1u, 1u, 100u);
    idle = WaitTcs(RSC_TCS_OFF + 0x28u, 1u, 1u, 10u);
    if (idle) {
        W32(g_Rsc, RSC_TCS_OFF + 0x2Cu, 0u);
        for (ULONG i = 0; i < 4u; i++) {
            W32(g_Rsc, RSC_TCS_OFF + 0x34u + 24u * i, svMsg[i]);
            W32(g_Rsc, RSC_TCS_OFF + 0x38u + 24u * i, svAddr[i]);
            W32(g_Rsc, RSC_TCS_OFF + 0x3Cu + 24u * i, svData[i]);
        }
        W32(g_Rsc, RSC_TCS_OFF + 0x2Cu, svCmdEn);
    }
    W32(g_Rsc, RSC_TCS_OFF + 0x08u, 1u);
    if (R32(g_Rsc, RSC_TCS_OFF + 0x00u) != svIrqEn) {
        W32(g_Rsc, RSC_TCS_OFF + 0x00u, svIrqEn);
    }
    return ok && idle;
}

/* Clock / PLL / RCG / Poll helpers */
static BOOLEAN PollReg(volatile UCHAR * base, ULONG off, ULONG mask, ULONG exp, ULONG timeoutUs)
{
    for (ULONG t = 0; t <= timeoutUs; t += 5u) {
        ULONG v = R32(base, off);
        if (v == 0xFFFFFFFFu) return FALSE;
        if ((v & mask) == exp) return TRUE;
        StallUs(5u);
    }
    return FALSE;
}

static BOOLEAN PollBit0Clear(volatile UCHAR * base, ULONG off, ULONG maxUs)
{
    for (ULONG t = 0; t <= maxUs; t += 5u) {
        ULONG v = R32(base, off);
        if (v != 0xFFFFFFFFu && (v & 1u) == 0u) return TRUE;
        StallUs(5u);
    }
    return FALSE;
}

static BOOLEAN EnableBranch(volatile UCHAR * base, ULONG off, BOOLEAN allowHwcg, BOOLEAN delayOnly)
{
    ULONG v = R32(base, off);
    if (v == 0xFFFFFFFFu) return FALSE;
    if ((v & 1u) == 0u) W32(base, off, v | 1u);
    if (delayOnly) {
        StallUs(15u);
        return R32(base, off) != 0xFFFFFFFFu;
    }
    for (ULONG t = 0; t <= 500u; t += 5u) {
        v = R32(base, off);
        if (v == 0xFFFFFFFFu) return FALSE;
        if ((v & 1u) && (((v & 0x80000000u) == 0u) || (allowHwcg && (v & 2u)))) return TRUE;
        StallUs(5u);
    }
    return FALSE;
}

static BOOLEAN ProgramRcg(volatile UCHAR * base, ULONG cmdOff, ULONG cfgVal)
{
    ULONG cmd = R32(base, cmdOff), cfg, newCfg;
    BOOLEAN forced = FALSE, ok;
    if (cmd == 0xFFFFFFFFu) return FALSE;
    if ((cmd & 2u) == 0u) {
        W32(base, cmdOff, cmd | 2u);
        forced = TRUE;
    }
    if (!PollReg(base, cmdOff, 0x80000000u, 0u, 500u)) return FALSE;
    cfg = R32(base, cmdOff + 4u);
    newCfg = (cfg & ~0x0010371Fu) | cfgVal;
    if (newCfg != cfg) W32(base, cmdOff + 4u, newCfg);
    cmd = R32(base, cmdOff);
    W32(base, cmdOff, cmd | 1u);
    ok = PollReg(base, cmdOff, 1u, 0u, 500u);
    if (forced) {
        cmd = R32(base, cmdOff);
        W32(base, cmdOff, cmd & ~2u);
    }
    return ok;
}

static BOOLEAN ConfigLucidPll(ULONG pllOff, ULONG lVal, ULONG alphaVal, BOOLEAN lockRun)
{
    ULONG mode = R32(g_Gpucc, pllOff + PLL_OFF_MODE);
    ULONG op, curL, curA, user;
    if (mode == 0xFFFFFFFFu) return FALSE;
    if (lockRun) {
        op = R32(g_Gpucc, pllOff + PLL_OFF_OPMODE);
        curL = R32(g_Gpucc, pllOff + PLL_OFF_L_VAL);
        curA = R32(g_Gpucc, pllOff + PLL_OFF_ALPHA_VAL);
        user = R32(g_Gpucc, pllOff + PLL_OFF_USER_CTL);
        if ((mode & 0x80000005u) == 0x80000005u && op == 1u && (user & 1u) &&
            (curL & 0xFFFFu) == lVal && (curA & 0xFFFFu) == alphaVal) {
            return TRUE;
        }
        W32(g_Gpucc, pllOff + PLL_OFF_MODE, mode & ~1u);
    } else {
        W32(g_Gpucc, pllOff + PLL_OFF_MODE, 0u);
    }
    W32(g_Gpucc, pllOff + PLL_OFF_OPMODE, 0u);
    if (!lockRun) W32(g_Gpucc, pllOff + PLL_OFF_USER_CTL, 0u);
    StallUs(2u);

    W32(g_Gpucc, pllOff + PLL_OFF_L_VAL, 0x44440000u | lVal);
    W32(g_Gpucc, pllOff + PLL_OFF_ALPHA_VAL, alphaVal);
    W32(g_Gpucc, pllOff + PLL_OFF_CONFIG_CTL, 0x20485699u);
    W32(g_Gpucc, pllOff + PLL_OFF_CONFIG_CTL_U, 0x00182261u);
    W32(g_Gpucc, pllOff + PLL_OFF_CONFIG_CTL_U1, 0x82AA299Cu);
    W32(g_Gpucc, pllOff + PLL_OFF_USER_CTL_U, 0x00000005u);
    W32(g_Gpucc, pllOff + PLL_OFF_TEST_CTL_U, 0x00000003u);
    W32(g_Gpucc, pllOff + PLL_OFF_TEST_CTL_U1, 0x00009000u);
    W32(g_Gpucc, pllOff + PLL_OFF_TEST_CTL_U2, 0x00000034u);
    if (!lockRun) return TRUE;

    mode = R32(g_Gpucc, pllOff + PLL_OFF_MODE);
    W32(g_Gpucc, pllOff + PLL_OFF_MODE, mode | 4u);
    W32(g_Gpucc, pllOff + PLL_OFF_OPMODE, 1u);
    if (!PollReg(g_Gpucc, pllOff + PLL_OFF_MODE, 0x80000000u, 0x80000000u, 1500u)) return FALSE;
    user = R32(g_Gpucc, pllOff + PLL_OFF_USER_CTL);
    W32(g_Gpucc, pllOff + PLL_OFF_USER_CTL, user | 1u);
    mode = R32(g_Gpucc, pllOff + PLL_OFF_MODE);
    W32(g_Gpucc, pllOff + PLL_OFF_MODE, mode | 1u);
    return (R32(g_Gpucc, pllOff + PLL_OFF_MODE) & 0x80000005u) == 0x80000005u;
}

static BOOLEAN CxAxiGateOpen(VOID)
{
    if (g_Gcc == NULL || g_Gpucc == NULL) return FALSE;
    ULONG bcr = R32(g_Gcc, GCC_GPU_BCR);
    ULONG cfg = R32(g_Gcc, GCC_GPU_CFG_AHB_CBCR);
    if ((bcr & 1u) != 0 || (cfg & 1u) == 0 || ((cfg & 0x80000000u) && (cfg & 2u) == 0)) return FALSE;
    ULONG cxBcr = R32(g_Gpucc, GPUCC_CX_BCR);
    ULONG cxGds = R32(g_Gpucc, GPUCC_CX_GDSCR);
    if (cxBcr == 0xFFFFFFFFu || (cxBcr & 1u) != 0) return FALSE;
    if ((cxGds & 0x80000001u) != 0x80000000u) return FALSE;
    return ((R32(g_Gpucc, GPUCC_CXO_CBCR) & 0x80000001u) == 1u) &&
           ((R32(g_Gpucc, GPUCC_CX_GMU_CBCR) & 0x80000001u) == 1u);
}

static BOOLEAN GxAxiGateOpen(VOID)
{
    if (!CxAxiGateOpen()) return FALSE;
    ULONG gxBcr = R32(g_Gpucc, GPUCC_GX_BCR);
    ULONG gxGds = R32(g_Gpucc, GPUCC_GX_GDSCR);
    if (gxBcr == 0xFFFFFFFFu || (gxBcr & 1u) != 0) return FALSE;
    return (gxGds & 0x80000000u) != 0u;
}

/* Per-address-space reusable GPU VA interval allocator (guarded by As->Lock) */
static VOID AsVaInitLocked(A650_AS *As, ULONGLONG VaEnd)
{
    while (As->VaFreeHead != NULL) {
        VA_NODE *n = As->VaFreeHead;
        As->VaFreeHead = n->Next;
        ExFreePoolWithTag(n, A650_POOL_TAG);
    }
    As->VaEnd = VaEnd;
    As->VaFreeHead = (VA_NODE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(VA_NODE), A650_POOL_TAG);
    if (As->VaFreeHead != NULL) {
        As->VaFreeHead->Next = NULL;
        As->VaFreeHead->Start = A650_VA_USER_START;
        As->VaFreeHead->End = VaEnd;
    }
}

static VOID AsVaDestroyLocked(A650_AS *As)
{
    while (As->VaFreeHead != NULL) {
        VA_NODE *n = As->VaFreeHead;
        As->VaFreeHead = n->Next;
        ExFreePoolWithTag(n, A650_POOL_TAG);
    }
}

static ULONGLONG AsVaAllocLocked(A650_AS *As, SIZE_T Bytes)
{
    ULONGLONG vaLimit = HwUserVaEnd();
    if (Bytes == 0 || (Bytes & (PAGE_SIZE - 1)) != 0) return 0;

    /* Pass 0: Prefer >= 512 MiB (0x20000000) so auto-allocated Gallium/WDDM BOs stay inside
     * proven L1 slot 0 [512 MiB..1 GiB) while keeping [0x02000000..0x20000000) (480 MiB) free
     * for Turnip bottom-up low-VA softpins; Pass 1 falls back to first-fit across [VA_START..vaLimit). */
    for (int pass = 0; pass < 2; pass++) {
        ULONGLONG minBase = (pass == 0) ? 0x20000000ULL : A650_VA_USER_START;
        VA_NODE **prev = &As->VaFreeHead;
        for (VA_NODE *cur = As->VaFreeHead; cur != NULL; prev = &cur->Next, cur = cur->Next) {
            ULONGLONG effEnd = (cur->End > vaLimit) ? vaLimit : cur->End;
            if (effEnd <= minBase || cur->Start >= effEnd) continue;
            ULONGLONG effStart = (cur->Start < minBase) ? minBase : cur->Start;
            ULONGLONG len = effEnd - effStart;
            ULONGLONG pad = (effStart == cur->Start && len >= (ULONGLONG)Bytes + 2ULL * PAGE_SIZE) ? PAGE_SIZE : 0ULL;
            ULONGLONG start = effStart + pad;
            if (len < pad + Bytes) continue;

            if (start > cur->Start) {
                VA_NODE *rem = NULL;
                if (start + Bytes < cur->End) {
                    rem = (VA_NODE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(VA_NODE), A650_POOL_TAG);
                    if (rem == NULL) return 0;
                    rem->Start = start + Bytes;
                    rem->End = cur->End;
                    rem->Next = cur->Next;
                    cur->Next = rem;
                }
                cur->End = start;
            } else if (start + Bytes == cur->End) {
                *prev = cur->Next;
                ExFreePoolWithTag(cur, A650_POOL_TAG);
            } else {
                cur->Start = start + Bytes;
            }
            return start;
        }
    }
    return 0;
}

static BOOLEAN AsVaReserveLocked(A650_AS *As, ULONGLONG Va, SIZE_T Bytes)
{
    VA_NODE **prev = &As->VaFreeHead;
    if (Bytes == 0 || (Va & (PAGE_SIZE - 1)) != 0 || (Bytes & (PAGE_SIZE - 1)) != 0) return FALSE;
    for (VA_NODE *cur = As->VaFreeHead; cur != NULL; prev = &cur->Next, cur = cur->Next) {
        if (Va >= cur->Start && Va + Bytes <= cur->End) {
            if (Va == cur->Start && Va + Bytes == cur->End) {
                *prev = cur->Next;
                ExFreePoolWithTag(cur, A650_POOL_TAG);
            } else if (Va == cur->Start) {
                cur->Start += Bytes;
            } else if (Va + Bytes == cur->End) {
                cur->End = Va;
            } else {
                VA_NODE *hi = (VA_NODE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(VA_NODE), A650_POOL_TAG);
                if (hi == NULL) return FALSE;
                hi->Start = Va + Bytes;
                hi->End = cur->End;
                hi->Next = cur->Next;
                cur->End = Va;
                cur->Next = hi;
            }
            return TRUE;
        }
    }
    return FALSE;
}

static VOID AsVaFreeLocked(A650_AS *As, ULONGLONG Va, SIZE_T Bytes)
{
    VA_NODE **prev = &As->VaFreeHead;
    VA_NODE *cur, *node;
    ULONGLONG end = Va + Bytes;

    if (Va == 0 || Bytes == 0) return;
    while (*prev != NULL && (*prev)->Start < Va) {
        prev = &(*prev)->Next;
    }
    if (prev != &As->VaFreeHead) {
        VA_NODE *pnode = CONTAINING_RECORD(prev, VA_NODE, Next);
        if (pnode->End == Va) {
            pnode->End = end;
            if (pnode->Next != NULL && pnode->End == pnode->Next->Start) {
                VA_NODE *nx = pnode->Next;
                pnode->End = nx->End;
                pnode->Next = nx->Next;
                ExFreePoolWithTag(nx, A650_POOL_TAG);
            }
            return;
        }
    }
    cur = *prev;
    if (cur != NULL && end == cur->Start) {
        cur->Start = Va;
        return;
    }
    node = (VA_NODE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(VA_NODE), A650_POOL_TAG);
    if (node != NULL) {
        node->Start = Va;
        node->End = end;
        node->Next = cur;
        *prev = node;
    }
}

/* Targeted SMMU CB0 TLB invalidation (mainline arm-smmu-qcom.c flush_walk_prefer_tlbiasid).
 * Guarded by g_TlbLock so per-process unmaps never contend with g_HwLock ring submissions. */
static VOID Cb0TlbInvalidateAsid(USHORT Asid)
{
    /* S0ix / display-off low power: GPU SMMU may be power-collapsed by PEP; touching its
     * registers here hung the SoC during standby VidMm trimming. Defer to HwExitLowPower. */
    if (InterlockedCompareExchange(&g_HwLowPower, 0, 0) != 0) {
        InterlockedExchange(&g_TlbFlushPending, 1);
        return;
    }
    KeWaitForSingleObject(&g_TlbLock, Executive, KernelMode, FALSE, NULL);
    if (g_Cb0Active && g_Smmu != NULL) {
        DmbSy();
        if (g_SplitPagetables && Asid != 0u) {
            W32(g_Smmu, CB0_OFF + 0x610u, (ULONG)Asid); /* ARM_SMMU_CB_S1_TLBIASID */
        } else {
            W32(g_Smmu, CB0_OFF + 0x618u, 0u);          /* CB0_TLBIALL */
        }
        W32(g_Smmu, CB0_OFF + 0x7F0u, 0xFFFFFFFFu);     /* CB0_TLBSYNC */
        (void)PollBit0Clear(g_Smmu, CB0_OFF + 0x7F4u, 1000u);
        DmbSy();
        if (Asid == 0u) InterlockedExchange(&g_TlbFlushPending, 0);
    }
    KeReleaseMutex(&g_TlbLock, FALSE);
}

static BOOLEAN AsUnmapRangeLocked(A650_AS *As, ULONGLONG Va, SIZE_T Pages, BOOLEAN FlushTlb);

static BOOLEAN AsMapRangeLockedEx(A650_AS *As, ULONGLONG Va, const PFN_NUMBER *Pfns, ULONGLONG ContigPa,
                                  SIZE_T Pages, ULONGLONG Attr, BOOLEAN FlushTlb, PBOOLEAN OutNeedFlush)
{
    BOOLEAN overwrote = FALSE;
    SIZE_T newlyMapped = 0;
    if (As == NULL || As->L1Va == NULL) return FALSE;
    for (SIZE_T p = 0; p < Pages; p++) {
        ULONGLONG cur = Va + (ULONGLONG)p * PAGE_SIZE;
        ULONGLONG pa = (Pfns != NULL) ? ((ULONGLONG)Pfns[p] << PAGE_SHIFT) : (ContigPa + (ULONGLONG)p * PAGE_SIZE);
        ULONG l1i = (ULONG)((cur >> 30) & 0x1FFu);
        ULONG l2i = (ULONG)((cur >> 21) & 0x1FFu);
        ULONG l3i = (ULONG)((cur >> 12) & 0x1FFu);

        if (l1i >= A650_AS_L1_SLOTS || pa + PAGE_SIZE > (1ULL << 36)) {
            if (p > 0) (void)AsUnmapRangeLocked(As, Va, p, TRUE);
            return FALSE;
        }
        A650_L2_TABLE *t2 = As->L2[l1i];
        if (t2 == NULL) {
            t2 = (A650_L2_TABLE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(A650_L2_TABLE), A650_POOL_TAG);
            if (t2 == NULL) {
                if (p > 0) (void)AsUnmapRangeLocked(As, Va, p, TRUE);
                return FALSE;
            }
            t2->Va = (volatile ULONGLONG *)AllocContig36Cached(PAGE_SIZE, &t2->Pa);
            if (t2->Va == NULL) {
                ExFreePoolWithTag(t2, A650_POOL_TAG);
                if (p > 0) (void)AsUnmapRangeLocked(As, Va, p, TRUE);
                return FALSE;
            }
            DmbSy();
            As->L1Va[l1i] = t2->Pa | 3ULL;
            As->L2[l1i] = t2;
        }
        if (t2->L3Va[l2i] == NULL) {
            ULONGLONG l3Pa = 0;
            volatile ULONGLONG *l3 = (volatile ULONGLONG *)AllocContig36Cached(PAGE_SIZE, &l3Pa);
            if (l3 == NULL) {
                if (p > 0) (void)AsUnmapRangeLocked(As, Va, p, TRUE);
                return FALSE;
            }
            DmbSy();
            t2->Va[l2i] = l3Pa | 3ULL;
            t2->L3Va[l2i] = l3;
            t2->L3Pa[l2i] = l3Pa;
        }
        if (t2->L3Va[l2i][l3i] != 0ULL) {
            overwrote = TRUE;
        } else {
            newlyMapped++;
        }
        t2->L3Va[l2i][l3i] = pa | Attr;
    }
    DmbSy(); /* ARMv8 SMMU never caches invalid PTEs (mainline io-pgtable-arm.c:612 wmb()) */
    if (OutNeedFlush != NULL && overwrote) {
        *OutNeedFlush = TRUE;
    }
    if (FlushTlb && overwrote) {
        Cb0TlbInvalidateAsid(As->Asid);
    }
    As->MappedBytes += (ULONGLONG)newlyMapped * PAGE_SIZE;
    return TRUE;
}

static BOOLEAN AsMapRangeLocked(A650_AS *As, ULONGLONG Va, const PFN_NUMBER *Pfns, ULONGLONG ContigPa,
                                SIZE_T Pages, ULONGLONG Attr)
{
    return AsMapRangeLockedEx(As, Va, Pfns, ContigPa, Pages, Attr, TRUE, NULL);
}

/* Map a single repeated physical page (e.g. hardware PRR zero page) across [Va, Va + Pages*4K) */
static BOOLEAN AsMapRepeatPageLockedEx(A650_AS *As, ULONGLONG Va, ULONGLONG SinglePa,
                                       SIZE_T Pages, ULONGLONG Attr, BOOLEAN FlushTlb, PBOOLEAN OutNeedFlush)
{
    BOOLEAN overwrote = FALSE;
    SIZE_T newlyMapped = 0;
    if (As == NULL || As->L1Va == NULL || SinglePa == 0ULL || SinglePa + PAGE_SIZE > (1ULL << 36)) {
        return FALSE;
    }
    for (SIZE_T p = 0; p < Pages; p++) {
        ULONGLONG cur = Va + (ULONGLONG)p * PAGE_SIZE;
        ULONG l1i = (ULONG)((cur >> 30) & 0x1FFu);
        ULONG l2i = (ULONG)((cur >> 21) & 0x1FFu);
        ULONG l3i = (ULONG)((cur >> 12) & 0x1FFu);

        if (l1i >= A650_AS_L1_SLOTS) {
            if (p > 0) (void)AsUnmapRangeLocked(As, Va, p, TRUE);
            return FALSE;
        }
        A650_L2_TABLE *t2 = As->L2[l1i];
        if (t2 == NULL) {
            t2 = (A650_L2_TABLE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(A650_L2_TABLE), A650_POOL_TAG);
            if (t2 == NULL) {
                if (p > 0) (void)AsUnmapRangeLocked(As, Va, p, TRUE);
                return FALSE;
            }
            t2->Va = (volatile ULONGLONG *)AllocContig36Cached(PAGE_SIZE, &t2->Pa);
            if (t2->Va == NULL) {
                ExFreePoolWithTag(t2, A650_POOL_TAG);
                if (p > 0) (void)AsUnmapRangeLocked(As, Va, p, TRUE);
                return FALSE;
            }
            DmbSy();
            As->L1Va[l1i] = t2->Pa | 3ULL;
            As->L2[l1i] = t2;
        }
        if (t2->L3Va[l2i] == NULL) {
            ULONGLONG l3Pa = 0;
            volatile ULONGLONG *l3 = (volatile ULONGLONG *)AllocContig36Cached(PAGE_SIZE, &l3Pa);
            if (l3 == NULL) {
                if (p > 0) (void)AsUnmapRangeLocked(As, Va, p, TRUE);
                return FALSE;
            }
            DmbSy();
            t2->Va[l2i] = l3Pa | 3ULL;
            t2->L3Va[l2i] = l3;
            t2->L3Pa[l2i] = l3Pa;
        }
        if (t2->L3Va[l2i][l3i] != 0ULL) {
            overwrote = TRUE;
        } else {
            newlyMapped++;
        }
        t2->L3Va[l2i][l3i] = SinglePa | Attr;
    }
    DmbSy();
    if (OutNeedFlush != NULL && overwrote) {
        *OutNeedFlush = TRUE;
    }
    if (FlushTlb && overwrote) {
        Cb0TlbInvalidateAsid(As->Asid);
    }
    As->MappedBytes += (ULONGLONG)newlyMapped * PAGE_SIZE;
    return TRUE;
}

static BOOLEAN AsUnmapRangeLocked(A650_AS *As, ULONGLONG Va, SIZE_T Pages, BOOLEAN FlushTlb)
{
    SIZE_T unmapped = 0;
    if (As == NULL) return FALSE;
    for (SIZE_T p = 0; p < Pages; p++) {
        ULONGLONG cur = Va + (ULONGLONG)p * PAGE_SIZE;
        ULONG l1i = (ULONG)((cur >> 30) & 0x1FFu);
        ULONG l2i = (ULONG)((cur >> 21) & 0x1FFu);
        ULONG l3i = (ULONG)((cur >> 12) & 0x1FFu);
        if (l1i < A650_AS_L1_SLOTS && As->L2[l1i] != NULL && As->L2[l1i]->L3Va[l2i] != NULL) {
            if (As->L2[l1i]->L3Va[l2i][l3i] != 0ULL) {
                As->L2[l1i]->L3Va[l2i][l3i] = 0ULL;
                unmapped++;
            }
        }
    }
    if (As->MappedBytes >= (ULONGLONG)unmapped * PAGE_SIZE) {
        As->MappedBytes -= (ULONGLONG)unmapped * PAGE_SIZE;
    } else {
        As->MappedBytes = 0ULL;
    }
    if (FlushTlb && unmapped > 0) {
        Cb0TlbInvalidateAsid(As->Asid);
    } else {
        DmbSy();
    }
    return (unmapped > 0) ? TRUE : FALSE;
}

static VOID AsFreeTables(A650_AS *As)
{
    if (As == NULL) return;
    for (ULONG i = 0; i < A650_AS_L1_SLOTS; i++) {
        A650_L2_TABLE *t2 = As->L2[i];
        if (t2 == NULL) continue;
        for (ULONG j = 0; j < 512u; j++) {
            if (t2->L3Va[j] != NULL) {
                FreeContig36Cached((PVOID)t2->L3Va[j], PAGE_SIZE);
            }
        }
        if (t2->Va != NULL) {
            FreeContig36Cached((PVOID)t2->Va, PAGE_SIZE);
        }
        ExFreePoolWithTag(t2, A650_POOL_TAG);
        As->L2[i] = NULL;
    }
    if (As->L1Va != NULL) {
        FreeContig36Cached((PVOID)As->L1Va, PAGE_SIZE);
        As->L1Va = NULL;
        As->L1Pa = 0ULL;
    }
}

USHORT HwAsidAlloc(VOID)
{
    USHORT asid = 0u;
    KIRQL oldIrql;

    if (!g_HwAsidPoolInit) {
        return 0u;
    }
    KeAcquireSpinLock(&g_HwAsidLock, &oldIrql);
    asid = A650AsidAlloc(&g_HwAsidPool);
    if (asid == 0u) {
        for (ULONG w = 0u; w < A650_EXT_ASID_WORDS; w++) {
            if (g_HwExtAsidBitmap[w] != ~0ULL) {
                for (ULONG b = 0u; b < 64u; b++) {
                    ULONGLONG mask = 1ULL << b;
                    if ((g_HwExtAsidBitmap[w] & mask) == 0ULL) {
                        g_HwExtAsidBitmap[w] |= mask;
                        asid = (USHORT)(A650_EXT_ASID_BASE + w * 64u + b);
                        break;
                    }
                }
                break;
            }
        }
    }
    KeReleaseSpinLock(&g_HwAsidLock, oldIrql);
    return asid;
}

VOID HwAsidFree(USHORT Asid)
{
    KIRQL oldIrql;

    if (!g_HwAsidPoolInit || Asid < A650_ASID_MIN) {
        return;
    }
    KeAcquireSpinLock(&g_HwAsidLock, &oldIrql);
    if (Asid <= A650_ASID_MAX) {
        A650AsidFree(&g_HwAsidPool, Asid);
    } else if (Asid >= A650_EXT_ASID_BASE &&
               Asid < (A650_EXT_ASID_BASE + A650_EXT_ASID_WORDS * 64u)) {
        ULONG idx = (ULONG)(Asid - A650_EXT_ASID_BASE);
        g_HwExtAsidBitmap[idx >> 6] &= ~(1ULL << (idx & 63u));
    }
    KeReleaseSpinLock(&g_HwAsidLock, oldIrql);
}

ULONG HwNextCtxSeqno(VOID)
{
    return (ULONG)InterlockedIncrement(&g_HwNextCtxSeqno);
}

A650_AS *HwAsCreate(USHORT Asid, ULONG CtxSeqno)
{
    A650_AS *as = (A650_AS *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(A650_AS), A650_POOL_TAG);
    if (as == NULL) return NULL;
    as->Refs = 1;
    as->Asid = (Asid != 0u) ? Asid : A650_ASID_KERNEL_CB0;
    as->OwnsAsid = FALSE;
    as->CtxSeqno = CtxSeqno;
    as->LastSubmitFence = 0u;
    for (ULONG r = 0; r < A650_NR_RINGS; r++) {
        as->LastRingFence[r] = 0u;
    }
    as->ProcessTag = NULL;
    KeInitializeMutex(&as->Lock, 0);
    as->L1Va = (volatile ULONGLONG *)AllocContig36Cached(PAGE_SIZE, &as->L1Pa);
    if (as->L1Va == NULL) {
        ExFreePoolWithTag(as, A650_POOL_TAG);
        return NULL;
    }
    /* Always initialize VA allocator for the full 64 GiB split-TTBR0 window so early
     * processes created before HwStart() still see the same VA ceiling as MSM_PARAM_VA_SIZE.
     * AsVaAllocLocked() and MSM_INFO_SET_IOVA enforce HwUserVaEnd() dynamically. */
    AsVaInitLocked(as, A650_VA_USER_END_SPLIT);
    return as;
}

A650_AS *HwAsCreateDevice(PVOID ProcessTag)
{
    USHORT asid = HwAsidAlloc();
    if (asid == 0u) {
        return NULL;
    }
    ULONG seq = HwNextCtxSeqno();
    A650_AS *as = HwAsCreate(asid, seq);
    if (as == NULL) {
        HwAsidFree(asid);
        return NULL;
    }
    as->OwnsAsid = TRUE;
    as->ProcessTag = ProcessTag;
    return as;
}

VOID HwAsAddRef(A650_AS *As)
{
    if (As != NULL) {
        InterlockedIncrement(&As->Refs);
    }
}

VOID HwAsRelease(A650_AS *As)
{
    if (As == NULL) return;
    if (InterlockedDecrement(&As->Refs) == 0) {
        USHORT asid = As->Asid;
        BOOLEAN ownsAsid = As->OwnsAsid;
        ULONGLONG l1Pa = As->L1Pa;
        if (g_HwReady && KeGetCurrentIrql() == PASSIVE_LEVEL) {
            for (ULONG r = 0; r < A650_NR_RINGS; r++) {
                ULONG rf = As->LastRingFence[r];
                if (rf != 0u && !HwIsFenceDonePublic(rf)) {
                    (void)HwWaitFence(rf, 2000u);
                }
            }
            ULONG lastFence = As->LastSubmitFence;
            if (lastFence != 0u && !HwIsFenceDonePublic(lastFence)) {
                (void)HwWaitFence(lastFence, 2000u);
            }
            /* Scrub any ring whose cached TTBR0/memptrs still references this dying AS
             * so a subsequent preemption can never load a freed L1 page table PA! */
            if (g_DefaultAs != NULL && As != g_DefaultAs) {
                KeWaitForSingleObject(&g_HwLock, Executive, KernelMode, FALSE, NULL);
                if (g_HwReady && g_DefaultAs != NULL && g_MemptrsVa != NULL) {
                    ULONGLONG defTtbr0 = g_DefaultAs->L1Pa | ((ULONGLONG)g_DefaultAs->Asid << 48);
                    for (ULONG r = 0; r < A650_NR_RINGS; r++) {
                        ULONGLONG memTtbr0 = ((ULONGLONG)g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_TTBR0_LO + 1u] << 32) |
                                             (ULONGLONG)g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_TTBR0_LO];
                        ULONGLONG memPa = memTtbr0 & 0x0000FFFFFFFFFFFFULL;
                        USHORT memAsid = (USHORT)(memTtbr0 >> 48);
                        if (g_RingTtbr0Pa[r] == l1Pa || g_RingAsid[r] == asid ||
                            memPa == l1Pa || memAsid == asid) {
                            g_RingTtbr0Pa[r] = g_DefaultAs->L1Pa;
                            g_RingAsid[r] = g_DefaultAs->Asid;
                            g_RingCtxSeqno[r] = 0u;
                            g_RingLastPreemptGen[r] = 0xFFFFFFFFu;
                            g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_TTBR0_LO]      = (ULONG)(defTtbr0 & 0xFFFFFFFFULL);
                            g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_TTBR0_LO + 1u] = (ULONG)(defTtbr0 >> 32);
                            g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_TTBR0_LO + 2u] = 0u;
                        }
                    }
                    DmbSy();
                }
                KeReleaseMutex(&g_HwLock, FALSE);
            }
        }
        /* Ensure SMMU TLB drops all entries tagged with this ASID before freeing page tables */
        Cb0TlbInvalidateAsid(asid);
        AsVaDestroyLocked(As);
        AsFreeTables(As);
        if (ownsAsid && asid != 0u) {
            HwAsidFree(asid);
        }
        ExFreePoolWithTag(As, A650_POOL_TAG);
    }
}

A650_AS *HwDefaultAs(VOID)
{
    return g_DefaultAs;
}

static volatile LONG g_AsidLastFence[A650_ASID_TABLE_SIZE] = {0};

ULONGLONG HwAsTtbr0Pa(const A650_AS *As)   { return (As != NULL) ? As->L1Pa : 0ULL; }
USHORT    HwAsId(const A650_AS *As)        { return (As != NULL) ? As->Asid : 0u; }
PVOID     HwAsProcessTag(const A650_AS *As){ return (As != NULL) ? As->ProcessTag : NULL; }
ULONG     HwAsLastFence(const A650_AS *As) { return (As != NULL) ? As->LastSubmitFence : 0u; }
ULONG     HwAsLastRingFence(const A650_AS *As, ULONG Ring) { return (As != NULL && Ring < A650_NR_RINGS) ? As->LastRingFence[Ring] : 0u; }
ULONG     HwAsidLastFence(USHORT Asid)     { return (Asid < A650_ASID_TABLE_SIZE) ? (ULONG)InterlockedCompareExchange(&g_AsidLastFence[Asid], 0, 0) : 0u; }

/* Kernel TTBR1 global 3-level table mapper (L1 slot 0 only, covers SQE/RING/MEMPTRS/PWRUP/PREEMPT) */
static BOOLEAN KernTtbr1MapLocked(ULONGLONG Off, ULONGLONG ContigPa, SIZE_T Pages, ULONGLONG Attr)
{
    if (g_Cb0KernL1Va == NULL) return FALSE;
    for (SIZE_T p = 0; p < Pages; p++) {
        ULONGLONG cur = Off + (ULONGLONG)p * PAGE_SIZE;
        ULONGLONG pa = ContigPa + (ULONGLONG)p * PAGE_SIZE;
        ULONG l1i = (ULONG)((cur >> 30) & 0x1FFu);
        ULONG l2i = (ULONG)((cur >> 21) & 0x1FFu);
        ULONG l3i = (ULONG)((cur >> 12) & 0x1FFu);
        if (l1i != 0u || pa + PAGE_SIZE > (1ULL << 36)) return FALSE;
        if (g_Cb0KernL2 == NULL) {
            g_Cb0KernL2 = (A650_L2_TABLE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(A650_L2_TABLE), A650_POOL_TAG);
            if (g_Cb0KernL2 == NULL) return FALSE;
            g_Cb0KernL2->Va = (volatile ULONGLONG *)AllocContig36Cached(PAGE_SIZE, &g_Cb0KernL2->Pa);
            if (g_Cb0KernL2->Va == NULL) {
                ExFreePoolWithTag(g_Cb0KernL2, A650_POOL_TAG);
                g_Cb0KernL2 = NULL;
                return FALSE;
            }
            DmbSy();
            g_Cb0KernL1Va[0] = g_Cb0KernL2->Pa | 3ULL;
        }
        if (g_Cb0KernL2->L3Va[l2i] == NULL) {
            ULONGLONG l3Pa = 0;
            volatile ULONGLONG *l3 = (volatile ULONGLONG *)AllocContig36Cached(PAGE_SIZE, &l3Pa);
            if (l3 == NULL) return FALSE;
            DmbSy();
            g_Cb0KernL2->Va[l2i] = l3Pa | 3ULL;
            g_Cb0KernL2->L3Va[l2i] = l3;
            g_Cb0KernL2->L3Pa[l2i] = l3Pa;
        }
        g_Cb0KernL2->L3Va[l2i][l3i] = pa | Attr;
    }
    DmbSy();
    return TRUE;
}

static BOOLEAN KernTtbr1MapMdlLocked(ULONGLONG Off, PMDL Mdl, SIZE_T Pages, ULONGLONG Attr)
{
    PPFN_NUMBER pfns;
    if (g_Cb0KernL1Va == NULL || Mdl == NULL) return FALSE;
    pfns = MmGetMdlPfnArray(Mdl);
    for (SIZE_T p = 0; p < Pages; p++) {
        ULONGLONG cur = Off + (ULONGLONG)p * PAGE_SIZE;
        ULONGLONG pa = ((ULONGLONG)pfns[p]) << PAGE_SHIFT;
        ULONG l1i = (ULONG)((cur >> 30) & 0x1FFu);
        ULONG l2i = (ULONG)((cur >> 21) & 0x1FFu);
        ULONG l3i = (ULONG)((cur >> 12) & 0x1FFu);
        if (l1i != 0u || pa + PAGE_SIZE > (1ULL << 36)) return FALSE;
        if (g_Cb0KernL2 == NULL) {
            g_Cb0KernL2 = (A650_L2_TABLE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(A650_L2_TABLE), A650_POOL_TAG);
            if (g_Cb0KernL2 == NULL) return FALSE;
            g_Cb0KernL2->Va = (volatile ULONGLONG *)AllocContig36Cached(PAGE_SIZE, &g_Cb0KernL2->Pa);
            if (g_Cb0KernL2->Va == NULL) {
                ExFreePoolWithTag(g_Cb0KernL2, A650_POOL_TAG);
                g_Cb0KernL2 = NULL;
                return FALSE;
            }
            DmbSy();
            g_Cb0KernL1Va[0] = g_Cb0KernL2->Pa | 3ULL;
        }
        if (g_Cb0KernL2->L3Va[l2i] == NULL) {
            ULONGLONG l3Pa = 0;
            volatile ULONGLONG *l3 = (volatile ULONGLONG *)AllocContig36Cached(PAGE_SIZE, &l3Pa);
            if (l3 == NULL) return FALSE;
            DmbSy();
            g_Cb0KernL2->Va[l2i] = l3Pa | 3ULL;
            g_Cb0KernL2->L3Va[l2i] = l3;
            g_Cb0KernL2->L3Pa[l2i] = l3Pa;
        }
        g_Cb0KernL2->L3Va[l2i][l3i] = pa | Attr;
    }
    DmbSy();
    return TRUE;
}

static VOID KernTtbr1FreeLocked(VOID)
{
    if (g_Cb0KernL2 != NULL) {
        for (ULONG j = 0; j < 512u; j++) {
            if (g_Cb0KernL2->L3Va[j] != NULL) {
                FreeContig36Cached((PVOID)g_Cb0KernL2->L3Va[j], PAGE_SIZE);
            }
        }
        if (g_Cb0KernL2->Va != NULL) {
            FreeContig36Cached((PVOID)g_Cb0KernL2->Va, PAGE_SIZE);
        }
        ExFreePoolWithTag(g_Cb0KernL2, A650_POOL_TAG);
        g_Cb0KernL2 = NULL;
    }
    if (g_Cb0KernL1Va != NULL) {
        FreeContig36Cached((PVOID)g_Cb0KernL1Va, PAGE_SIZE);
        g_Cb0KernL1Va = NULL;
        g_Cb0KernL1Pa = 0ULL;
    }
}

/* GMU HFI + RSCC + PDC boot (Stage 5B) */
typedef struct { ULONG Iova, Pages, Off; } GMU_EXT;
static const GMU_EXT kGmuExtents[9] = {
    { 0x00004000u, 17u,  0u }, { 0x00100000u,  9u, 17u },
    { 0x00200000u, 19u, 26u }, { 0x00300000u, 28u, 45u },
    { 0x60000000u,  1u, 73u }, { 0x60001000u,  1u, 74u },
    { 0x60002000u,  4u, 75u }, { 0x60006000u,  4u, 79u },
    { 0x00144000u, 28u, 83u }, /* a650_gmu.bin blk[6] 0x144000(0x13000) + blk[7] 0x157000(0x9000) */
};

static BOOLEAN HfiSendWait(volatile ULONG * hfiVa, ULONG seq, ULONG msgId,
                           const ULONG *pay, ULONG words, PCSTR label)
{
    volatile ULONG *qh0 = hfiVa + 6u, *qh1 = hfiVa + 18u;
    volatile ULONG *d0 = hfiVa + 1024u, *d1 = hfiVa + 2048u;
    ULONG r0, w0, count = words + 1u, padded = (count + 3u) & ~3u, hdr;

    DmbSy();
    r0 = qh0[10]; w0 = qh0[11];
    if (r0 >= 1024u || w0 >= 1024u || ((r0 - w0 - 1u) & 1023u) < padded) return FALSE;
    hdr = (seq << 20) | (count << 8) | (msgId & 0xFFu);
    d0[w0] = hdr;
    for (ULONG i = 0; i < words; i++) d0[(w0 + 1u + i) & 1023u] = pay[i];
    for (ULONG i = count; i < padded; i++) d0[(w0 + i) & 1023u] = 0xFAFAFAFAu;
    DmbSy();
    qh0[11] = (w0 + padded) & 1023u;
    DmbSy();
    W32(g_Gmu, GMU_H2G_SET, 1u);

    for (ULONG poll = 0; poll < 5000u; poll++) {
        DmbSy();
        ULONG r1 = qh1[10], w1 = qh1[11];
        if (r1 >= 1024u || w1 >= 1024u) return FALSE;
        if (r1 == w1) {
            qh1[8] = 1u;
            DmbSy();
            /* GMU typically ACKs in 20-80 us; fast-poll first 2 ms to minimize g_HwLock hold time */
            StallUs((poll < 100u) ? 20u : 200u);
            continue;
        }
        ULONG rhdr = d1[r1], rcnt = (rhdr >> 8) & 0xFFu, rpad = (rcnt + 3u) & ~3u;
        ULONG pkt[19];
        if (rcnt < 3u || rcnt > 19u || rpad > ((w1 - r1) & 1023u)) return FALSE;
        for (ULONG i = 0; i < rcnt; i++) pkt[i] = d1[(r1 + i) & 1023u];
        DmbSy();
        qh1[10] = (r1 + rpad) & 1023u;
        DmbSy();
        if ((rhdr & 0xFFu) == 100u || ((rhdr >> 16) & 0xFu) != 1u) return FALSE;
        if ((pkt[1] >> 20) != seq) continue;
        if (pkt[2] != 0u) {
            LogPrint("hw: HFI %s err=0x%08x\n", label, pkt[2]);
            return FALSE;
        }
        return TRUE;
    }
    LogPrint("hw: HFI %s timeout\n", label);
    return FALSE;
}

static BOOLEAN BootPowerAndGmuLocked(PUCHAR fwBuf)
{
    CMD_DB_ARC cx, mx, mxc, gfx;
    ULONG fwLen = 0, br, cxGds, off = 0, fwVer;
    volatile ULONGLONG *ptL1, *ptL2Lo, *ptL2Hi, *ptL3L0, *ptL3L1, *ptL3H;
    volatile UCHAR * dataVa;
    volatile ULONG * hfiVa;
    ULONG hfiMsg[160];

    LogPrint("hw: [1] BootPowerAndGmuLocked enter\n");
    g_CmdDb  = MapIo(PA_CMD_DB, SZ_CMD_DB);
    g_Rsc    = MapIo(PA_APPS_RSC_DRV2, SZ_APPS_RSC_DRV2);
    g_Gcc    = MapIo(PA_GCC, SZ_GCC);
    g_Gpucc  = MapIo(PA_GPUCC, SZ_GPUCC);
    if (!g_CmdDb || !g_Gcc || !g_Gpucc) {
        LogPrint("hw: [1] MapIo failed cmddb=%p gcc=%p gpucc=%p\n", g_CmdDb, g_Gcc, g_Gpucc);
        return FALSE;
    }
    LogPrint("hw: [2] GCC_GPU_BCR=0x%x CFG_AHB=0x%x\n", R32(g_Gcc, GCC_GPU_BCR), R32(g_Gcc, GCC_GPU_CFG_AHB_CBCR));

    if ((R32(g_Gcc, GCC_GPU_BCR) & 1u) != 0) {
        LogPrint("hw: GCC_GPU_BCR asserted!\n");
        return FALSE;
    }

    /* SM8250: the platform PEP + thermal drivers already manage APPS_RSC_DRV2; skip direct TCS0 writes */
    LogPrint("hw: [3] enabling GCC/GPUCC branches (cx_gdscr=0x%x)\n", R32(g_Gpucc, GPUCC_CX_GDSCR));

    if (!EnableBranch(g_Gcc, GCC_GPU_CFG_AHB_CBCR, TRUE, FALSE)) return FALSE;
    if ((R32(g_Gcc, GCC_APCS_GPLL_ENA_VOTE) & 1u) == 0u) {
        W32(g_Gcc, GCC_APCS_GPLL_ENA_VOTE, R32(g_Gcc, GCC_APCS_GPLL_ENA_VOTE) | 1u);
    }
    if (!PollReg(g_Gcc, GCC_GPLL0_MODE, 0x80000000u, 0x80000000u, 500u)) return FALSE;
    br = R32(g_Gcc, GCC_APCS_CLK_BR_ENA_VOTE);
    if ((br & 0x00018000u) != 0x00018000u) {
        W32(g_Gcc, GCC_APCS_CLK_BR_ENA_VOTE, br | 0x00018000u);
        StallUs(10u);
    }

    cxGds = R32(g_Gpucc, GPUCC_CX_GDSCR);
    if (cxGds & 1u) {
        W32(g_Gpucc, GPUCC_CX_GDSCR, cxGds & ~1u);
        StallUs(2u);
    }
    if (!PollReg(g_Gpucc, GPUCC_CX_GDSCR, 0x80000000u, 0x80000000u, 1500u)) {
        LogPrint("hw: GPUCC_CX_GDSC timeout (0x%x)\n", R32(g_Gpucc, GPUCC_CX_GDSCR));
        return FALSE;
    }
    LogPrint("hw: [3a] CX_GDSC on (0x%x), enabling branches\n", R32(g_Gpucc, GPUCC_CX_GDSCR));

    (void)EnableBranch(g_Gpucc, GPUCC_HLOS1_VOTE_SMMU_CBCR, FALSE, FALSE);
    (void)EnableBranch(g_Gcc, GCC_GPU_MEMNOC_GFX_CBCR, TRUE, FALSE);
    (void)EnableBranch(g_Gcc, GCC_GPU_SNOC_DVM_GFX_CBCR, FALSE, TRUE);
    (void)EnableBranch(g_Gcc, GCC_DDRSS_GPU_AXI_CBCR, FALSE, TRUE);

    /* SM8250 GPUCC branches (gpucc-sm8250.c) */
    (void)EnableBranch(g_Gpucc, GPUCC_CRC_AHB_CBCR, FALSE, FALSE);
    (void)EnableBranch(g_Gpucc, GPUCC_AHB_CBCR, FALSE, TRUE);
    (void)EnableBranch(g_Gpucc, GPUCC_CXO_AON_CBCR, FALSE, FALSE);
    (void)EnableBranch(g_Gpucc, GPUCC_CXO_CBCR, FALSE, FALSE);
    (void)EnableBranch(g_Gpucc, GPUCC_CX_GMU_CBCR, FALSE, FALSE);

    if ((R32(g_Gpucc, GPUCC_GX_GDSCR) & 1u) == 0u) {
        W32(g_Gpucc, GPUCC_GX_GDSCR, R32(g_Gpucc, GPUCC_GX_GDSCR) | 1u);
    }
    SleepMs(2u);
    if (!CxAxiGateOpen()) {
        LogPrint("hw: CX AXI gate failed to open\n");
        return FALSE;
    }
    LogPrint("hw: [3b] CX AXI gate open, mapping GMU/RSCC/SMMU\n");

    g_Gmu    = MapIo(PA_GMU_CORE, SZ_GMU_CORE);
    g_CxMisc = NULL;
    g_Rscc   = MapIo(PA_RSCC, SZ_RSCC);
    g_Pdc    = MapIo(PA_GMU_PDC, SZ_GMU_PDC);
    g_Smmu   = MapIo(PA_KGSL_SMMU, SZ_KGSL_SMMU);
    g_Tsens2 = MapIo(PA_TSENS2, SZ_TSENS2); /* SM8250 TSENS0 (0x0C263000, sensor 15 = gpuss-0-usr) */
    if (!g_Gmu || !g_Rscc || !g_Pdc || !g_Smmu) return FALSE;
    if (ELISH_PORT && !ElishFindSmmuBanks()) return FALSE;
    LogPrint("hw: [3c] mapped; reading GMU_CM3_SYSRESET & CB2\n");
    if (R32(g_Gmu, GMU_CM3_SYSRESET) != 1u || (R32(g_Smmu, CB2_OFF) & 1u) != 0) {
        LogPrint("hw: GMU or CB2 not clean at start (rst=%x cb2=%x)\n",
                 R32(g_Gmu, GMU_CM3_SYSRESET), R32(g_Smmu, CB2_OFF));
        return FALSE;
    }
    LogPrint("hw: [3d] GMU & CB2 clean, loading a650_gmu.bin\n");

    if (!ReadFwPair(L"\\SystemRoot\\System32\\drivers\\elish-gpu\\a650_gmu.bin",
                    L"\\??\\C:\\Windows\\System32\\drivers\\elish-gpu\\a650_gmu.bin",
                    fwBuf, 131072u, &fwLen)) {
        LogPrint("hw: missing a650_gmu.bin\n");
        return FALSE;
    }

    g_GmuPoolVa = AllocContig36(GMU_POOL_PAGES * PAGE_SIZE, &g_GmuPoolPa);
    if (g_GmuPoolVa == NULL) return FALSE;

    ptL1   = (volatile ULONGLONG *)((PUCHAR)g_GmuPoolVa + 0x0000u);
    ptL2Lo = (volatile ULONGLONG *)((PUCHAR)g_GmuPoolVa + 0x1000u);
    ptL2Hi = (volatile ULONGLONG *)((PUCHAR)g_GmuPoolVa + 0x2000u);
    ptL3L0 = (volatile ULONGLONG *)((PUCHAR)g_GmuPoolVa + 0x3000u);
    ptL3L1 = (volatile ULONGLONG *)((PUCHAR)g_GmuPoolVa + 0x4000u);
    ptL3H  = (volatile ULONGLONG *)((PUCHAR)g_GmuPoolVa + 0x5000u);

    ptL1[0] = (g_GmuPoolPa + 0x1000ULL) | 3ULL;
    ptL1[1] = (g_GmuPoolPa + 0x2000ULL) | 3ULL;
    ptL2Lo[0] = (g_GmuPoolPa + 0x3000ULL) | 3ULL;
    ptL2Lo[1] = (g_GmuPoolPa + 0x4000ULL) | 3ULL;
    ptL2Hi[256] = (g_GmuPoolPa + 0x5000ULL) | 3ULL;

    /* Pre-fill 0x00004000..0x003FFFFF with a zeroed scratch page (like Linux 16MB icache BO)
     * so Cortex-M3 prefetch/BSS accesses never hit a CB2 translation fault, then overlay kGmuExtents. */
    {
        ULONGLONG dummyPa = g_GmuPoolPa + (6ULL + 111ULL) * PAGE_SIZE;
        for (ULONG p = 4u; p < 512u; p++) {
            ptL3L0[p] = dummyPa | 0x0000000000000E03ULL;
        }
        for (ULONG p = 0u; p < 512u; p++) {
            ptL3L1[p] = dummyPa | 0x0000000000000E03ULL;
        }
    }
    for (ULONG e = 0; e < RTL_NUMBER_OF(kGmuExtents); e++) {
        for (ULONG p = 0; p < kGmuExtents[e].Pages; p++) {
            ULONGLONG va = (ULONGLONG)kGmuExtents[e].Iova + (ULONGLONG)p * PAGE_SIZE;
            ULONGLONG pa = g_GmuPoolPa + (6ULL + kGmuExtents[e].Off + p) * PAGE_SIZE;
            volatile ULONGLONG * l3 = ((va >> 21) == 0ULL) ? ptL3L0 :
                                     ((va >> 21) == 1ULL) ? ptL3L1 : ptL3H;
            l3[(va >> 12) & 0x1FFu] = pa | 0x0000000000000E03ULL;
        }
    }
    DmbSy();

    dataVa = (volatile UCHAR *)g_GmuPoolVa + 0x6000u;
    hfiVa = (volatile ULONG *)(dataVa + 79u * PAGE_SIZE);

    while (off + 16u <= fwLen) {
        ULONG addr = Le32(fwBuf + off), blen = Le32(fwBuf + off + 4u);
        off += 16u;
        if (blen > fwLen - off || (addr & 3u) || (blen & 3u)) return FALSE;
        if (blen > 0u) {
            if (addr + blen <= 0x00004000u) {
                for (ULONG w = 0; w < blen; w += 4u) W32(g_Gmu, GMU_ITCM_OFF + addr + w, Le32(fwBuf + off + w));
            } else if (addr >= 0x10004000u && (addr - 0x10004000u) + blen <= 0x00004000u) {
                ULONG db = addr - 0x10004000u;
                for (ULONG w = 0; w < blen; w += 4u) W32(g_Gmu, GMU_DTCM_OFF + db + w, Le32(fwBuf + off + w));
            } else if (addr >= 0x00004000u && addr + blen <= 0x00015000u) {
                volatile ULONG * dst = (volatile ULONG *)(dataVa + (addr - 0x00004000u));
                for (ULONG w = 0; w < blen; w += 4u) dst[w >> 2] = Le32(fwBuf + off + w);
            } else if (addr >= 0x00157000u && addr + blen <= 0x00160000u) {
                volatile ULONG * dst = (volatile ULONG *)(dataVa + (83u + 19u) * PAGE_SIZE + (addr - 0x00157000u));
                for (ULONG w = 0; w < blen; w += 4u) dst[w >> 2] = Le32(fwBuf + off + w);
            } else {
                LogPrint("hw: a650_gmu.bin unexpected segment addr=0x%08x len=0x%x\n", addr, blen);
                return FALSE;
            }
        }
        off += blen;
    }
    DmbSy();

    hfiVa[1] = 168u; hfiVa[2] = 6u; hfiVa[3] = 12u; hfiVa[4] = 3u; hfiVa[5] = 3u;
    for (ULONG q = 0; q < 3u; q++) {
        volatile ULONG * qh = hfiVa + 6u + 12u * q;
        qh[0] = 1u; qh[1] = 0x60006000u + (q + 1u) * PAGE_SIZE;
        qh[2] = 0xA00u | q; qh[3] = 1024u; qh[6] = 1u; qh[7] = 1u; qh[8] = 1u;
    }
    DmbSy();

    /* Program KGSL-SMMU CB2 for GMU (SID 5, ASID 2) */
    LogPrint("hw: [3e] a650_gmu.bin loaded, programming SMMU CB2\n");
    SmG(0x0C08u, (R32(g_Smmu, 0x0C08u) & ~0x30000u) | 0x20000u);
    {
        ULONG nsacr = R32(g_Smmu, 0x0010u);
        if (nsacr & (1u << 26)) SmG(0x0010u, nsacr & ~(1u << 26));
    }
    SmG(0x0070u, 0xFFFFFFFFu);
    if (!PollBit0Clear(g_Smmu, 0x0074u, 1000u)) return FALSE;
    SmG(0x0000u, (R32(g_Smmu, 0x0000u) & ~0x00C0FC37u) | 0x00C00406u);

    W32(g_Smmu, CB2_OFF + 0x000u, 0u);
    if (!ELISH_PORT) W32(g_Smmu, CB2_OFF + 0x004u, 0x0000032Bu);
    W32(g_Smmu, CB2_OFF + 0x610u, 2u);
    W32(g_Smmu, CB2_OFF + 0x7F0u, 0xFFFFFFFFu);
    if (!PollBit0Clear(g_Smmu, CB2_OFF + 0x7F4u, 1000u)) return FALSE;
    if (!ElishPrepareBank(1u)) return FALSE;
    SmG(0x1808u, 1u);
    SmG(0x1008u, 0x0001F300u);
    W32(g_Smmu, CB2_OFF + 0x010u, 0x00038071u);
    W32(g_Smmu, CB2_OFF + 0x030u, 0x00803519u);
    W64(g_Smmu, CB2_OFF + 0x020u, g_GmuPoolPa | (2ULL << 48));
    W64(g_Smmu, CB2_OFF + 0x028u, (2ULL << 48));
    W32(g_Smmu, CB2_OFF + 0x038u, 0xF404FF44u);
    W32(g_Smmu, CB2_OFF + 0x03Cu, 0x0000EFE4u);
    W32(g_Smmu, CB2_OFF + 0x058u, R32(g_Smmu, CB2_OFF + 0x058u) & 0xC00001FEu);
    W32(g_Smmu, CB2_OFF + 0x610u, 2u);
    W32(g_Smmu, CB2_OFF + 0x7F0u, 0xFFFFFFFFu);
    if (!PollBit0Clear(g_Smmu, CB2_OFF + 0x7F4u, 1000u)) return FALSE;
    W32(g_Smmu, CB2_OFF + 0x000u, 0x00C00067u);
    /* Clear any pre-existing SMMU SMR entries matching GMU SID 5 (e.g. platform SMR[3])
     * to prevent ARM SMMU-500 Stream Match Conflict Fault (SMCF) on CM3 instruction fetch! */
    for (ULONG s = 0; !ELISH_PORT && s < 16u; s++) {
        ULONG smr = R32(g_Smmu, 0x0800u + s * 4u);
        if ((smr & 0x80000000u) && ((smr & 0x7FFFu) == 5u) && s != 2u) {
            LogPrint("hw: clearing conflicting SMR[%u]=0x%08x\n", s, smr);
            SmG(0x0800u + s * 4u, 0u);
        }
    }
    SmG(0x0048u, 0xFFFFFFFFu); /* clear SMMU GFSR */
    SmG(0x0808u, 0x84000005u); /* SM8250 GMU SID 5, mask 0x400 */
    SmG(0x0C08u, 0x00000302u);
    g_Cb2Active = TRUE;
    if (!ElishPublishBank(1u)) return FALSE;
    LogPrint("hw: [3f] CB2 programmed, loading RSCC ucode...\n");

    /* SM8250: pdc_in_aop = true (mainline a6xx_gmu.c:706) -> NEVER write g_Pdc!
     * Load RSCC SM8250 A650 ucode into PA_RSCC (0x03DE0000) BEFORE booting CM3. */
    W32(g_Rscc, RSCC_RSC_STATUS0_DRV0, 1u << 24);
    {
        static const ULONG kRscPairs[][2] = {
            { 0x002Cu, 1u }, { 0x0038u, 0u }, { 0x0034u, 0u }, { 0x0040u, 0u },
            { 0x003Cu, 0u }, { 0x0048u, 0x80000000u }, { 0x0044u, 0u }, { 0x0400u, 0u },
            { 0x0020u, 0x4520u }, { 0x0024u, 0x4510u }, { 0x0028u, 0x4514u },
        };
        static const ULONG kRscSeq[5] = {
            0xEAAAE5A0u, 0xE1A1EBABu, 0xA2E0A581u, 0xECAC82E2u, 0x0020EDADu
        };
        for (ULONG i = 0; i < RTL_NUMBER_OF(kRscPairs); i++) W32(g_Rscc, kRscPairs[i][0], kRscPairs[i][1]);
        for (ULONG i = 0; i < 5u; i++) W32(g_Rscc, RSCC_SEQ_MEM_0_DRV0 + i * 4u, kRscSeq[i]);
    }
    /* Mainline a6xx_gmu_rpmh_init() setup_pdc: enable GPU PDC (pdc_in_aop=true skips ucode only) */
    W32(g_Pdc, PDC_GPU_SEQ_START_ADDR, 0u);
    W32(g_Pdc, PDC_GPU_ENABLE_PDC, 0x80000001u);
    DmbSy();
    /* Mainline a6xx_rpmh_start(): wake GPU RSCC/PDC before GMU HFI DCVS_VOTE */
    W32(g_Gmu, 0x24C1Cu, 2u); /* GMU_RSCC_CONTROL_REQ = BIT(1) */
    (void)PollReg(g_Gmu, 0x24C20u, 2u, 2u, 10000u); /* GMU_RSCC_CONTROL_ACK */
    (void)PollReg(g_Rscc, RSCC_SEQ_BUSY_DRV0, 0xFFFFFFFFu, 0u, 10000u);
    W32(g_Gmu, 0x24C1Cu, 0u);
    LogPrint("hw: [3g] RSCC+PDC awake (ack=0x%x busy=0x%x), configuring GMU & releasing CM3 reset\n",
             R32(g_Gmu, 0x24C20u), R32(g_Rscc, RSCC_SEQ_BUSY_DRV0));

    /* Mainline a6xx_gmu_fw_start() for A650 (SM8250): FAL10 veto + TCM retention */
    W32(g_Gmu, 0x143C4u, 1u); /* GPU_GMU_CX_GMU_CX_FALNEXT_INTF (0x1f8f1) */
    W32(g_Gmu, 0x143C0u, 1u); /* GPU_GMU_CX_GMU_CX_FAL_INTF (0x1f8f0) */
    W32(g_Gmu, 0x14730u, 1u); /* GMU_GENERAL_7 (0x1f9cc): TCM retention */
    W32(g_Gmu, GMU_G2H_INTR_MASK, 0xFFFFFFFFu);
    W32(g_Gmu, GMU_AO_HOST_INTR_MASK, 0x7Fu);
    W32(g_Gmu, GMU_G2H_INTR_CLEAR, 0xFFFFFFFFu);
    W32(g_Gmu, GMU_AO_HOST_INTR_CLR, 0xFFFFFFFFu);
    W32(g_Gmu, 0x14300u, 0x09C40400u); /* GMU_PWR_COL_INTER_FRAME_CTRL (0x1f8c0) */
    W32(g_Gmu, GMU_RPMH_CTRL, 0x00000F11u); /* A650: RPMH_IF | LLC | DDR | MX | CX | GFX */
    W32(g_Gmu, GMU_RPMH_HYST_CTRL, 1u);
    W32(g_Gmu, GMU_AO_AHB_FENCE_RANGE_0, 0x802800A0u); /* A650: upper=0xa, lower=0xa0 */
    W32(g_Gmu, GMU_CM3_CFG, 0x4052u);
    W32(g_Gmu, GMU_SYS_BUS_CONFIG, 1u);
    W32(g_Gmu, GMU_ICACHE_CONFIG, 1u);
    W32(g_Gmu, GMU_DCACHE_CONFIG, 1u);
    W32(g_Gmu, 0x14608u, 0x06050200u); /* GMU_HFI_SFR_ADDR (0x1f982): A650 packed chipid */
    W32(g_Gmu, 0x14400u, 0x60002003u); /* GPU_GMU_CX_GMU_PWR_COL_CP_MSG (0x1f900): 16KB log @ 0x60002000 */
    W32(g_Gmu, 0x14404u, 0u);          /* GPU_GMU_CX_GMU_PWR_COL_CP_RESP (0x1f901) */

    fwVer = R32(g_Gmu, GMU_DTCM_VERSION_OFF);
    LogPrint("hw: [3h] GMU fwVer=0x%08x releasing CM3_SYSRESET\n", fwVer);
    W32(g_Gmu, GMU_CM3_FW_INIT_RESULT, 0u);
    W32(g_Gmu, GMU_CM3_BOOT_CONFIG, 2u);
    W32(g_Gmu, GMU_HFI_QTBL_ADDR, 0x60006000u);
    W32(g_Gmu, GMU_HFI_QTBL_INFO, 1u);
    W32(g_Gmu, GMU_CM3_SYSRESET, 0u);

    {
        ULONG rmask = (fwVer <= 0x20010004u) ? 0xFFFFFFFFu : 0x1FFu;
        ULONG rwant = (fwVer <= 0x20010004u) ? 0xBABEFACEu : 0x100u;
        BOOLEAN ok = FALSE;
        for (ULONG ms = 0; ms < 500u; ms++) {
            if ((R32(g_Gmu, GMU_CM3_FW_INIT_RESULT) & rmask) == rwant) { ok = TRUE; break; }
            SleepMs(1u);
        }
        if (!ok) {
            LogPrint("hw: CM3 init timeout res=0x%08x busy=0x%x gfsr=0x%x gfsynr0=0x%x cb2_fsr=0x%x cb2_far=0x%llx gmu_cbcr=0x%x\n",
                     R32(g_Gmu, GMU_CM3_FW_INIT_RESULT), R32(g_Gmu, GMU_CM3_FW_BUSY),
                     R32(g_Smmu, 0x0048u), R32(g_Smmu, 0x0050u),
                     R32(g_Smmu, CB2_OFF + 0x058u), R64(g_Smmu, CB2_OFF + 0x060u),
                     R32(g_Gpucc, GPUCC_CX_GMU_CBCR));
            return FALSE;
        }
    }

    LogPrint("hw: [4] CM3 booted! Starting HFI...\n");

    W32(g_Gmu, GMU_HFI_INIT, 1u);
    if (!PollReg(g_Gmu, GMU_HFI_CTRL_STATUS, 1u, 1u, 200000u)) {
        LogPrint("hw: HFI_INIT timeout\n");
        return FALSE;
    }

    /* HFI startup sequence (exact mainline a6xx_hfi.c for SM8250 Adreno 650):
     * PERF_TBL -> BW_TBL -> CORE_START -> START -> DCVS_VOTE */
    {
        /* SM8250 gpu_opp_table + kona-v2-gpu-oc.dtsi:
         * 0, 305, 400, 441.6, 490, 525, 587 (NOM), 670 (NOM_L1), 845 (TURBO), 940 MHz (TURBO_L0) */
        static const ULONG kGk[10]  = { 0u, 305000u, 400000u, 441600u, 490000u, 525000u, 587000u, 670000u, 845000u, 940000u };
        static const ULONG kGvl[10] = { 0u, 0x40u,   0x80u,   0x90u,   0xC0u,   0xE0u,   0x100u,  0x140u,  0x180u,  0x190u  };
        static const ULONG kMk[2] = { 0u, 200000u };
        static const ULONG kMvl[2] = { 0u, 0x30u };
        CMD_DB_ARC gxArc = {0}, cxArc = {0};
        (void)CmdDbLookupArc("gfx.lvl", &gxArc);
        (void)CmdDbLookupArc("cx.lvl", &cxArc);
        LogPrint("hw: [4a] cmd-db gxArc=%u cxArc=%u\n", gxArc.NumVlvls, cxArc.NumVlvls);

        RtlZeroMemory(hfiMsg, sizeof(hfiMsg));
        hfiMsg[0] = ELISH_PORT ? 8u : 10u; hfiMsg[1] = 2u;   /* elish: table stops at 670 MHz; 845/940 are overclocks and hung the GPU */
        for (ULONG i = 0; i < 10u; i++) {
            ULONG gxIdx = (i == 0u) ? 0u : FindArcIdx(&gxArc, kGvl[i]);
            ULONG cxIdx = (i == 0u) ? 0u : FindArcIdx(&cxArc, kGvl[i]);
            hfiMsg[2u + 3u * i] = (gxIdx << 0) | (cxIdx << 16);
            hfiMsg[3u + 3u * i] = 0xFFFFFFFFu;
            hfiMsg[4u + 3u * i] = kGk[i];
        }
        for (ULONG i = 0; i < 2u; i++) {
            ULONG cxIdx = (i == 0u) ? 0u : FindArcIdx(&cxArc, kMvl[i]);
            hfiMsg[50u + 2u * i] = cxIdx;
            hfiMsg[51u + 2u * i] = kMk[i];
        }
        if (!HfiSendWait(hfiVa, 1u, 4u, hfiMsg, 58u, "PERF_TBL")) return FALSE;

        /* SM8250 a650_build_bw_table() + Level 1 max LPDDR5 2736 MHz (kona-gpu.dtsi index=11):
         * Windows has no Linux icc-osm-l3 voter, so GMU BW_TBL Level 1 votes MC0 + SH0 + ACV
         * via RPMh BCM_TCS_CMD(commit=1, valid=1, x=0, y=vote) so LPDDR5/LLCC run at full speed. */
        RtlZeroMemory(hfiMsg, sizeof(hfiMsg));
        hfiMsg[0]  = 2u;          /* bw_level_num: 0=idle, 1=max LPDDR5 2736 MHz */
        hfiMsg[1]  = 1u;          /* cnoc_cmds_num */
        hfiMsg[2]  = 3u;          /* ddr_cmds_num */
        hfiMsg[3]  = 0x01u;       /* cnoc_wait_bitmask */
        hfiMsg[4]  = 0x01u;       /* ddr_wait_bitmask */
        hfiMsg[5]  = 0x500A4u;    /* cnoc_cmds_addrs[0] */
        hfiMsg[11] = 0x40000000u; /* cnoc_cmds_data[0][0] */
        hfiMsg[17] = 0x60000001u; /* cnoc_cmds_data[1][0] */
        hfiMsg[23] = 0x50000u;    /* ddr_cmds_addrs[0] (SH0/MC0) */
        hfiMsg[24] = 0x50004u;    /* ddr_cmds_addrs[1] (MC0/SH0) */
        hfiMsg[25] = 0x5007Cu;    /* ddr_cmds_addrs[2] (ACV) */
        /* Level 0 (idle): commit=1, valid=0 */
        hfiMsg[31] = 0x40000000u; /* ddr_cmds_data[0][0] */
        hfiMsg[32] = 0x40000000u; /* ddr_cmds_data[0][1] */
        hfiMsg[33] = 0x40000000u; /* ddr_cmds_data[0][2] */
        /* Level 1 (max LPDDR5 2736 MHz = 10944 MB/s = 0x2AC0, ACV_APPS = 0x8) */
        hfiMsg[39] = 0x60002AC0u; /* ddr_cmds_data[1][0] */
        hfiMsg[40] = 0x60002AC0u; /* ddr_cmds_data[1][1] */
        hfiMsg[41] = 0x60000008u; /* ddr_cmds_data[1][2] */
        if (!HfiSendWait(hfiVa, 2u, 3u, hfiMsg, 159u, "BW_TBL")) return FALSE;

        hfiMsg[0] = 0u;
        if (!HfiSendWait(hfiVa, 3u, 14u, hfiMsg, 1u, "CORE_START")) return FALSE;
        if (!HfiSendWait(hfiVa, 4u, 10u, hfiMsg, 0u, "START")) return FALSE;
        hfiMsg[0] = 1u; hfiMsg[1] = 1u; hfiMsg[2] = 0u;
        if (!HfiSendWait(hfiVa, 5u, 30u, hfiMsg, 3u, "DCVS_VOTE")) return FALSE;
        hfiMsg[0] = 1u; hfiMsg[1] = 6u; hfiMsg[2] = 1u;
        if (!HfiSendWait(hfiVa, 6u, 30u, hfiMsg, 3u, "DCVS_VOTE_NOM")) {
            LogPrint("hw: DCVS_VOTE_NOM(6,1) failed, falling back to (6,0)\n");
            hfiMsg[0] = 1u; hfiMsg[1] = 6u; hfiMsg[2] = 0u;
            (void)HfiSendWait(hfiVa, 7u, 30u, hfiMsg, 3u, "DCVS_VOTE_NOM0");
        }
        g_IfpcEnabled = FALSE;
        g_HfiVa = hfiVa;
        g_HfiSeq = 8u;
        InterlockedExchange(&g_CurrentFState, 0);
        InterlockedExchange64(&g_CurrentFreqHz, 587000000LL);
        LogPrint("hw: SM8250 GMU READY PLL0 mode=0x%08x L=0x%08x\n",
                 R32(g_Gpucc, GPUCC_PLL0_BASE + PLL_OFF_MODE),
                 R32(g_Gpucc, GPUCC_PLL0_BASE + PLL_OFF_L_VAL));
    }

    /* Unlock SM8250 EPSS CPU clusters (LITTLE 0x18591000, BIG 0x18592000, PRIME 0x18593000):
     * the platform DSDT has no ACPI _CPC / qcpep, leaving all 8 Kryo 585 cores stuck at boot freq (~1.13 GHz).
     * Hardware EPSS LUTs + LMh thermal limits are pre-programmed by TZ/AOP; writing maxIdx to
     * REG_PERF_STATE (+0x320) safely unlocks full 1.80 / 2.42 / 2.84 GHz with autonomous LMh protection. */
    {
        static const ULONGLONG kEpssBase[3] = { 0x18591000ULL, 0x18592000ULL, 0x18593000ULL };
        for (ULONG d = 0u; d < 3u; d++) {   /* SM8250 EPSS: 4x A55 / 3x A77 / 1x A77 prime */
            volatile UCHAR *epss = MapIo(kEpssBase[d], 0x1000u);
            if (epss == NULL) {
                continue;
            }
            ULONG curIdx = R32(epss, 0x320u) & 0xFFu;
            ULONG curDs  = R32(epss, 0x020u);
            ULONG curMHz = ((curDs & 0xFFu) * 192u + 5u) / 10u;
            ULONG maxIdx = curIdx;
            ULONG maxMHz = curMHz;
            ULONG prevLval = 0xFFFFFFFFu;
            ULONG prevCc = 0xFFFFFFFFu;
            for (ULONG i = 0u; i < 40u; i++) {
                ULONG row  = R32(epss, 0x100u + i * 4u);
                ULONG lval = row & 0xFFu;
                ULONG src  = (row >> 30) & 3u;
                ULONG cc   = (row >> 16) & 7u;
                ULONG mhz  = src ? ((lval * 192u + 5u) / 10u) : 300u;
                if (i > 0u && lval == prevLval && cc == prevCc) {
                    break;
                }
                prevLval = lval;
                prevCc   = cc;
                if (lval > 0u) {
                    maxIdx = i;
                    maxMHz = mhz;
                }
            }
            W32(epss, 0x320u, maxIdx);
            KeStallExecutionProcessor(200u);
            ULONG newDs  = R32(epss, 0x020u);
            ULONG newMHz = ((newDs & 0xFFu) * 192u + 5u) / 10u;
            LogPrint("hw: SM8250 EPSS cluster%u: idx %u->%u (%u -> %u MHz, lutMax=%u MHz)\n",
                     d, curIdx, maxIdx, curMHz, newMHz, maxMHz);
            UnmapIo(&epss, 0x1000u);
        }
    }

    W32(g_Gmu, GMU_H2G_SET, 1u << 30);
    g_OobHeld = TRUE;
    if (!PollReg(g_Gmu, GMU_G2H_INTR_INFO, 1u << 31, 1u << 31, 20000u)) {
        LogPrint("hw: OOB_REQUEST timeout\n");
        return FALSE;
    }
    W32(g_Gmu, GMU_G2H_INTR_CLEAR, 1u << 31);
    if (!GxAxiGateOpen()) {
        LogPrint("hw: GX AXI gate failed to open after OOB\n");
        return FALSE;
    }
    g_Kgsl = MapIo(PA_KGSL, SZ_KGSL);
    LogPrint("hw: [5a] OOB+GX gate open, g_Kgsl=%p\n", g_Kgsl);
    return g_Kgsl != NULL;
}

/* Adreno 650 (SM8250 / Kona) HwInit register tables (exact Linux a6xx_catalog.c + a6xx_gpu.c) */
static const ULONG kA650Gbif[5][2] = {
    {0x3C03u, 0x00071620u}, {0x3C04u, 0x00071620u},
    {0x3C05u, 0x00071620u}, {0x3C06u, 0x00071620u}, {0x0011u, 0x00000003u},
};
static const ULONG kA650AoHwcg[3][2] = {
    {0x23B09u, 0x00020202u}, {0x23B0Au, 0x00010111u}, {0x23B0Bu, 0x00005555u},
};
static const ULONG kA650Hwcg[49][2] = {
    {0x00B0u,0x02222222u},{0x00B4u,0x02222220u},{0x00B8u,0x00000080u},{0x00BCu,0x0000F3CFu},
    {0x00C0u,0x02222222u},{0x00C4u,0x22222222u},{0x00C8u,0x22222222u},{0x00CCu,0x00022222u},
    {0x00D0u,0x11111111u},{0x00D4u,0x11111111u},{0x00D8u,0x11111111u},{0x00DCu,0x00011111u},
    {0x00E0u,0x77777777u},{0x00E4u,0x77777777u},{0x00E8u,0x77777777u},{0x00ECu,0x00077777u},
    {0x00F0u,0x22222222u},{0x00F4u,0x01002222u},{0x00F8u,0x00002220u},{0x0100u,0x00040F00u},
    {0x0104u,0x25222022u},{0x0105u,0x00005555u},{0x0106u,0x00000011u},{0x0107u,0x00445044u},
    {0x0108u,0x04222222u},{0x0111u,0x00002222u},{0x0114u,0x00222222u},{0x0117u,0x00000002u},
    {0x011Bu,0x00002222u},{0x0109u,0x00004000u},{0x0112u,0x00002222u},{0x0115u,0x00000200u},
    {0x011Cu,0x00000000u},{0x010Au,0x00000000u},{0x0113u,0x00000000u},{0x0116u,0x04104004u},
    {0x011Du,0x00000000u},{0x0120u,0x00000222u},{0x0121u,0x00000111u},{0x0122u,0x00000777u},
    {0x010Bu,0x22222222u},{0x010Du,0x00000004u},{0x010Cu,0x00000002u},{0x0533u,0x00000182u},
    {0x0044u,0x00000000u},{0x0042u,0x00000000u},{0x0118u,0x00000222u},{0x0119u,0x00000111u},
    {0x011Au,0x00000555u},
};
/* Exact Linux a650_protect_regs[] (a6xx_catalog.c:543-583) */
#define A650_PROT_RDONLY(base, count)   (((count) << 18) | (base))
#define A650_PROT_NORDWR(base, count)   ((1u << 31) | ((count) << 18) | (base))
static const ULONG kA650Protect[39] = {
    A650_PROT_RDONLY(0x00000u, 0x04FFu), A650_PROT_RDONLY(0x00501u, 0x0005u),
    A650_PROT_RDONLY(0x0050Bu, 0x02F4u), A650_PROT_NORDWR(0x0050Eu, 0x0000u),
    A650_PROT_NORDWR(0x00510u, 0x0000u), A650_PROT_NORDWR(0x00534u, 0x0000u),
    A650_PROT_NORDWR(0x00800u, 0x0082u), A650_PROT_NORDWR(0x008A0u, 0x0008u),
    A650_PROT_NORDWR(0x008ABu, 0x0024u), A650_PROT_RDONLY(0x008DEu, 0x00AEu),
    A650_PROT_NORDWR(0x00900u, 0x004Du), A650_PROT_NORDWR(0x0098Du, 0x0272u),
    A650_PROT_NORDWR(0x00E00u, 0x0001u), A650_PROT_NORDWR(0x00E03u, 0x000Cu),
    A650_PROT_NORDWR(0x03C00u, 0x00C3u), A650_PROT_RDONLY(0x03CC4u, 0x1FFFu),
    A650_PROT_NORDWR(0x08630u, 0x01CFu), A650_PROT_NORDWR(0x08E00u, 0x0000u),
    A650_PROT_NORDWR(0x08E08u, 0x0000u), A650_PROT_NORDWR(0x08E50u, 0x001Fu),
    A650_PROT_NORDWR(0x08E80u, 0x027Fu), A650_PROT_NORDWR(0x09624u, 0x01DBu),
    A650_PROT_NORDWR(0x09E60u, 0x0011u), A650_PROT_NORDWR(0x09E78u, 0x0187u),
    A650_PROT_NORDWR(0x0A630u, 0x01CFu), A650_PROT_NORDWR(0x0AE02u, 0x0000u),
    A650_PROT_NORDWR(0x0AE50u, 0x032Fu), A650_PROT_NORDWR(0x0B604u, 0x0000u),
    A650_PROT_NORDWR(0x0B608u, 0x0007u), A650_PROT_NORDWR(0x0BE02u, 0x0001u),
    A650_PROT_NORDWR(0x0BE20u, 0x17DFu), A650_PROT_NORDWR(0x0F000u, 0x0BFFu),
    A650_PROT_RDONLY(0x0FC00u, 0x1FFFu), A650_PROT_NORDWR(0x18400u, 0x1FFFu),
    A650_PROT_NORDWR(0x1A800u, 0x1FFFu), A650_PROT_NORDWR(0x1F400u, 0x0443u),
    A650_PROT_RDONLY(0x1F844u, 0x007Bu), A650_PROT_NORDWR(0x1F887u, 0x001Bu),
    A650_PROT_NORDWR(0x1F8C0u, 0x0000u),
};

static uint32_t LlccRd0(void *ctx, uint32_t off)   { (void)ctx; return R32(g_Llcc0, off); }
static uint32_t LlccRdBc(void *ctx, uint32_t off)  { (void)ctx; return R32(g_LlccBcast, off); }
static void     LlccWrBc(void *ctx, uint32_t off, uint32_t v) { (void)ctx; W32(g_LlccBcast, off, v); }
static uint32_t LlccRdAnd(void *ctx, uint32_t off) { (void)ctx; return R32(g_LlccBcastAnd, off); }
static void     LlccStall(void *ctx, uint32_t us)  { (void)ctx; StallUs(us); }

static VOID HwLlcActivateLocked(VOID)
{
    /* SM8250 Stage 1: bypass LLCC system cache (avoid SM8550 LLCC MMIO addresses) */
    g_LlccGpuActive = FALSE;
    g_LlccHtwActive = FALSE;
}

static BOOLEAN ProgramA650AndStartCpLocked(PUCHAR fwBuf)
{
    ULONG zapLen = 0;

    /* Exact mainline Linux a6xx_gpu.c hw_init() for Adreno 650 (SM8250) */
    LogPrint("hw: [5c] ProgramA650AndStartCpLocked enter\n");
    KgslW32(0x3C45u, 0u);
    KgslW32(0x0016u, 0u);
    KgslW32(0xF803u, 0u); KgslW32(0xF800u, 0u); KgslW32(0xF801u, 0u); KgslW32(0xF802u, 0u);

    /* Enable 64-bit addressing on all A6xx blocks */
    KgslW32(0x0842u, 1u); /* CP_ADDR_MODE_CNTL */
    KgslW32(0x0C01u, 1u); /* VSC_ADDR_MODE_CNTL */
    KgslW32(0x8601u, 1u); /* GRAS_ADDR_MODE_CNTL */
    KgslW32(0x8E05u, 1u); /* RB_ADDR_MODE_CNTL */
    KgslW32(0x9E01u, 1u); /* PC_ADDR_MODE_CNTL */
    KgslW32(0xBE05u, 1u); /* HLSQ_ADDR_MODE_CNTL */
    KgslW32(0xA601u, 1u); /* VFD_ADDR_MODE_CNTL */
    KgslW32(0x9601u, 1u); /* VPC_ADDR_MODE_CNTL */
    KgslW32(0x0E00u, 1u); /* UCHE_ADDR_MODE_CNTL */
    KgslW32(0xAE01u, 1u); /* SP_ADDR_MODE_CNTL */
    KgslW32(0xB601u, 1u); /* TPL1_ADDR_MODE_CNTL */
    KgslW32(0xF810u, 1u); /* RBBM_SECVID_TSB_ADDR_MODE_CNTL */
    LogPrint("hw: [5d] SECVID_TSB + 64-bit addr mode done\n");

    for (ULONG i = 0; i < 3u; i++) GmuDwW32(kA650AoHwcg[i][0], kA650AoHwcg[i][1]);
    for (ULONG i = 0; i < RTL_NUMBER_OF(kA650Hwcg); i++) KgslW32(kA650Hwcg[i][0], kA650Hwcg[i][1]);
    KgslW32(0x0010u, 0x00000001u); /* RBBM_CLOCK_CNTL: enable HWCG */
    for (ULONG i = 0; i < 5u; i++) KgslW32(kA650Gbif[i][0], kA650Gbif[i][1]);
    HwLlcActivateLocked();

    KgslW32(0x050Bu, 0xFFFFFFFFu); /* RBBM_PERFCTR_GPU_BUSY_MASKED */
    KgslW32(0x0E05u, 0xFFFFFFC0u); KgslW32(0x0E06u, 0x0001FFFFu); /* UCHE_WRITE_RANGE_MAX */
    KgslW32(0x0E09u, 0xFFFFF000u); KgslW32(0x0E0Au, 0x0001FFFFu); /* UCHE_TRAP_BASE */
    KgslW32(0x0E07u, 0xFFFFF000u); KgslW32(0x0E08u, 0x0001FFFFu); /* UCHE_WRITE_THRU_BASE */
    KgslW32(0x0E18u, 0x00000804u); /* UCHE_FILTER_CNTL */
    KgslW32(0x0E17u, 0x00000004u); /* UCHE_CACHE_WAYS */
    KgslW32(0x08C2u, 0x02000140u); /* CP_ROQ_THRESHOLDS_2 */
    KgslW32(0x08C1u, 0x8040362Cu); /* CP_ROQ_THRESHOLDS_1 */
    KgslW32(0x08C3u, 128u);        /* CP_MEM_POOL_SIZE */
    KgslW32(0x9E00u, 0x00300200u); /* PC_DBG_ECO_CNTL (a650 prim_fifo_threshold) */
    KgslW32(0x098Du, 1u);          /* CP_AHB_CNTL */
    KgslW32(0x0500u, 1u);          /* RBBM_PERFCTR_CNTL */
    KgslW32(0x001Fu, 0x401FFFFFu); /* RBBM_INTERFACE_HANG_INT_CNTL (a650) */
    KgslW32(0x0E19u, 0x00000081u); /* UCHE_CLIENT_PF */
    KgslW32(0x0E3Cu, 0x00066906u); /* UCHE_CMDQ_CONFIG (SM8250) */

    /* TPL1 bicubic weights table (a650) */
    KgslW32(0xB608u, 0x00000000u);
    KgslW32(0xB609u, 0x3FE05FF4u);
    KgslW32(0xB60Au, 0x3FA0EBEEu);
    KgslW32(0xB60Bu, 0x3F5193EDu);
    KgslW32(0xB60Cu, 0x3F0243F0u);

    /* A650 CP_PROTECT (39 entries from Linux a650_protect_regs) */
    KgslW32(0x084Fu, 0x00000003u);
    for (ULONG i = 0; i < RTL_NUMBER_OF(kA650Protect); i++) KgslW32(0x0850u + i, kA650Protect[i]);

    /* A650 HW APRIV + UBWC 3.0 (HBB=16 -> hbb=3) */
    KgslW32(0x0844u, 0x6Fu);       /* CP_APRIV_CNTL */
    KgslW32(0x8E08u, 0x00000016u); /* RB_NC_MODE_CNTL (UBWC 3.0, HBB=16, AMSBC=1) */
    KgslW32(0xB604u, 0x00000006u); /* TPL1_NC_MODE_CNTL */
    KgslW32(0xAE02u, 0x00000026u); /* SP_NC_MODE_CNTL (uavflagprd_inv=2) */
    KgslW32(0x0E01u, 0x00600000u); /* UCHE_MODE_CNTL */
    KgslW32(0x0534u, 1u);          /* RBBM_VBIF_GX_RESET_STATUS / perf */
    LogPrint("hw: [5e] HWCG/GBIF/PROTECT/UBWC done\n");

    GmuDwW32(0x23B0Eu, 0xFF000000u);
    GmuDwW32(0x1F841u, (GmuDwR32(0x1F841u) & ~0xFFu) | 0x20u);
    GmuDwW32(0x1F842u, 4u);
    GmuDwW32(0x1F840u, 1u);
    KgslW32(0x0038u, 0u);
    KgslW32(0x0037u, 0xFFFFFFFFu);
    DsbSy();
    (void)KgslR32(0x0201u);

    RtlZeroMemory((PVOID)g_MemptrsVa, PAGE_SIZE);
    ULONGLONG initDefTtbr0 = ((g_DefaultAs != NULL) ? g_DefaultAs->L1Pa : 0ULL) |
                             ((ULONGLONG)((g_DefaultAs != NULL) ? g_DefaultAs->Asid : A650_ASID_KERNEL_CB0) << 48);
    for (ULONG r = 0; r < A650_NR_RINGS; r++) {
        RtlZeroMemory((PVOID)g_RingVa[r], 8u * PAGE_SIZE);
        g_RingWptr[r] = 0u;
        g_RingRestoreWptr[r] = FALSE;
        g_RingSubmittedFence[r] = 0u;
        g_RingTtbr0Pa[r] = (g_DefaultAs != NULL) ? g_DefaultAs->L1Pa : 0ULL;
        g_RingAsid[r] = (g_DefaultAs != NULL) ? g_DefaultAs->Asid : A650_ASID_KERNEL_CB0;
        g_RingCtxSeqno[r] = 0u;
        g_RingLastPreemptGen[r] = 0u;
        g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_TTBR0_LO]      = (ULONG)(initDefTtbr0 & 0xFFFFFFFFULL);
        g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_TTBR0_LO + 1u] = (ULONG)(initDefTtbr0 >> 32);
        g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_TTBR0_LO + 2u] = 0u;
    }
    InterlockedIncrement(&g_QueueGeneration);
    RtlZeroMemory(g_FenceRingTab, sizeof(g_FenceRingTab));
    g_CurRing = 0u;
    g_NextRing = 0u;
    g_CurRingEntryRptr = 0u;
    g_CurRingEntryDone = 0u;
    g_CurRingEntryMinDw = A650_PREEMPT_MIN_DW_SMMU;
    g_CurRingNeedProgress = FALSE;
    InterlockedExchange(&g_PreemptState, A650_PREEMPT_NONE);
    DmbSy();

    ULONGLONG vaSqe     = g_KernVaBase + A650_OFF_SQE;
    ULONGLONG vaRing    = g_KernVaBase + A650_OFF_RING;
    ULONGLONG vaMemptrs = g_KernVaBase + A650_OFF_MEMPTRS;
    ULONGLONG vaBrFence = vaMemptrs + (MEMPTRS_RING(0u) + MEMPTRS_OFF_FENCE_BR) * 4ULL;

    KgslW32(0x0800u, (ULONG)vaRing);                KgslW32(0x0801u, (ULONG)(vaRing >> 32));
    KgslW32(0x0802u, A650_RB_CNTL_DEFAULT);
    KgslW32(0x0804u, (ULONG)vaMemptrs);             KgslW32(0x0805u, (ULONG)(vaMemptrs >> 32));
    KgslW32(0x0807u, 0u); KgslW32(0x0885u, 0u);
    KgslW32(0x0830u, (ULONG)vaSqe);                 KgslW32(0x0831u, (ULONG)(vaSqe >> 32));

    if (R32(g_Gmu, GMU_AO_AHB_FENCE_STATUS) != 0u || KgslR32(0x0806u) != 0u) {
        LogPrint("hw: pre-SQE check fail AHB=%x RPTR=%x\n",
                 R32(g_Gmu, GMU_AO_AHB_FENCE_STATUS), KgslR32(0x0806u));
        return FALSE;
    }

    LogPrint("hw: [5f] starting SQE + CP_ME_INIT (vaSqe=0x%llx vaRing=0x%llx)\n", vaSqe, vaRing);
    KgslW32(0x0808u, 1u);
    DmbSy();

    /* Exact mainline a6xx_cp_init() (a6xx_gpu.c:901-928) -> fence 1 */
    volatile ULONG *r0va = g_RingVa[0];
    r0va[0]  = Pm4Type7(0x48u, 8u);
    r0va[1]  = 0x0000002Fu;
    r0va[2]  = 0x00000003u;
    r0va[3]  = 0x20000000u;
    r0va[4]  = 0u; r0va[5] = 0u; r0va[6] = 0u; r0va[7] = 0u; r0va[8] = 0u;
    r0va[9]  = Pm4Type4(0x0885u, 1u); r0va[10] = 1u;
    r0va[11] = Pm4Type7(0x46u, 4u);   r0va[12] = 0x80000004u; /* CACHE_FLUSH_TS | INT */
    r0va[13] = (ULONG)vaBrFence;
    r0va[14] = (ULONG)(vaBrFence >> 32); r0va[15] = 1u;
    DmbSy();
    KgslW32(0x0807u, 16u);
    for (ULONG i = 0; i < 5000u; i++) {
        DmbSy();
        if (g_MemptrsVa[MEMPTRS_RING(0u) + MEMPTRS_OFF_FENCE_BR] >= 1u) break;
        StallUs(100u);
    }
    if (g_MemptrsVa[MEMPTRS_RING(0u) + MEMPTRS_OFF_FENCE_BR] != 1u) {
        LogPrint("hw: A650 CP_ME_INIT timeout f=%u rptr=%x status=%x\n",
                 g_MemptrsVa[MEMPTRS_RING(0u) + MEMPTRS_OFF_FENCE_BR], KgslR32(0x0806u), KgslR32(0x0210u));
        return FALSE;
    }

    /* CP_SMMU_TABLE_UPDATE must target the GPU bank, never the GMU. */
    ULONG gpuBank = (CB0_OFF - 0x8000u) / 0x1000u;
    if (gpuBank >= 5u || CB0_OFF == CB2_OFF) return FALSE;
    LogPrint("hw: [5g] CP_ME_INIT fence 1 PASSED! GPU bank=%u\n", gpuBank);
    /* Security transition: APERTURE(GPU) + ZAP PAS13 + CP_SET_SECURE_MODE(0) */
    {
        ULONGLONG r0 = ~0ULL, r1 = 0ULL;
        (void)ScmCall64(0x42000C1BULL, 4ULL, 0xFFFF0000ULL | gpuBank, 0xFFFFFFFFULL,
                        0xFFFFFFFFULL, 0xFFFFFFFFULL, &r0, &r1);
        LogPrint("hw: CP_SMMU_APERTURE(CB%u) r0=%llx r1=%llx\n", gpuBank, r0, r1);
        if (r0 != 0 || r1 != 0) return FALSE;
    }

    if (KgslR32(0xF400u) != 0u) {
        if (!ReadFwPair(L"\\SystemRoot\\System32\\drivers\\elish-gpu\\a650_zap.elf",
                        L"\\??\\C:\\Windows\\System32\\drivers\\elish-gpu\\a650_zap.elf",
                        fwBuf, 131072u, &zapLen) || zapLen < 52u ||
            fwBuf[0] != 0x7F || fwBuf[1] != 'E' || fwBuf[2] != 'L' || fwBuf[3] != 'F') {
            LogPrint("hw: invalid/missing a650_zap.elf\n");
            return FALSE;
        }
        ULONG phoff = Le32(fwBuf + 28), phent = Le16(fwBuf + 42), phnum = Le16(fwBuf + 44);
        ULONG hashIdx = 0;
        if (phent != 32u || phnum < 2u || phnum > 16u || (ULONGLONG)phoff + phnum * 32ULL > zapLen) return FALSE;
        for (ULONG i = 1; i < phnum; i++) {
            if (((Le32(fwBuf + phoff + i * 32u + 24u) >> 24) & 7u) == 2u) { hashIdx = i; break; }
        }
        if (hashIdx == 0) return FALSE;
        ULONGLONG zlo = ~0ULL, zhi = 0;
        BOOLEAN reloc = FALSE;
        for (ULONG i = 0; i < phnum; i++) {
            ULONG pt = Le32(fwBuf + phoff + i * 32u + 0u), fl = Le32(fwBuf + phoff + i * 32u + 24u);
            ULONG ms = Le32(fwBuf + phoff + i * 32u + 20u), pa = Le32(fwBuf + phoff + i * 32u + 12u);
            if (pt != 1u || ((fl >> 24) & 7u) == 2u || ms == 0) continue;
            if (fl & (1u << 27)) reloc = TRUE;
            if (pa < zlo) zlo = pa;
            ULONGLONG e = ((ULONGLONG)pa + ms + 0xFFFULL) & ~0xFFFULL;
            if (e > zhi) zhi = e;
        }
        if (zlo >= zhi || (zhi - zlo) > SZ_ZAP_REGION) return FALSE;
        ULONG ehSz = Le32(fwBuf + phoff + 16u), hSz = Le32(fwBuf + phoff + hashIdx * 32u + 16u);
        ULONG hOff = Le32(fwBuf + phoff + hashIdx * 32u + 4u);
        ULONG metaPages = (ehSz + hSz + 0xFFFu) >> 12;
        ULONGLONG metaPa = 0;
        PUCHAR metaVa = (PUCHAR)AllocContig36(metaPages * PAGE_SIZE, &metaPa);
        if (metaVa == NULL) return FALSE;
        RtlCopyMemory(metaVa, fwBuf, ehSz);
        RtlCopyMemory(metaVa + ehSz, fwBuf + hOff, hSz);
        DmbSy();

        ULONGLONG r0 = ~0ULL, r1 = 0;
        (void)ScmCall64(0x42000201ULL, 2ULL | (2ULL << 6), 13ULL, metaPa, 0ULL, 0ULL, &r0, &r1);
        LogPrint("hw: PAS_INIT_IMAGE(13) r0=%llx r1=%llx\n", r0, r1);
        if (r0 == 0 && r1 == 0 && reloc) {
            (void)ScmCall64(0x42000202ULL, 3ULL, 13ULL, PA_ZAP_REGION, zhi - zlo, 0ULL, &r0, &r1);
            LogPrint("hw: PAS_MEM_SETUP(13) r0=%llx r1=%llx\n", r0, r1);
        }
        if (r0 == 0 && r1 == 0) {
            volatile UCHAR * zreg = MapIo(PA_ZAP_REGION, SZ_ZAP_REGION);
            ULONGLONG zbase = reloc ? zlo : PA_ZAP_REGION;
            if (zreg == NULL) {
                MmFreeContiguousMemorySpecifyCache(metaVa, metaPages * PAGE_SIZE, MmNonCached);
                return FALSE;
            }
            for (ULONG i = 0; i < phnum; i++) {
                ULONG pt = Le32(fwBuf + phoff + i * 32u + 0u), fl = Le32(fwBuf + phoff + i * 32u + 24u);
                ULONG ms = Le32(fwBuf + phoff + i * 32u + 20u);
                if (pt != 1u || ((fl >> 24) & 7u) == 2u || ms == 0) continue;
                ULONGLONG pa = Le32(fwBuf + phoff + i * 32u + 12u), at = pa - zbase;
                ULONG fs = Le32(fwBuf + phoff + i * 32u + 16u), fo = Le32(fwBuf + phoff + i * 32u + 4u);
                for (ULONG b = 0; b < fs; b++) zreg[at + b] = fwBuf[fo + b];
                for (ULONG b = fs; b < ms; b++) zreg[at + b] = 0;
            }
            DmbSy();
            MmUnmapIoSpace((PVOID)zreg, SZ_ZAP_REGION); /* MUST unmap BEFORE PAS_AUTH_RESET! */
            (void)ScmCall64(0x42000205ULL, 1ULL, 13ULL, 0ULL, 0ULL, 0ULL, &r0, &r1);
            LogPrint("hw: PAS_AUTH_RESET(13) r0=%llx r1=%llx\n", r0, r1);
        }
        MmFreeContiguousMemorySpecifyCache(metaVa, metaPages * PAGE_SIZE, MmNonCached);
        if (r0 != 0 || r1 != 0) return FALSE;
        g_ZapLoaded = TRUE;
    }

    r0va[16] = Pm4Type7(0x66u, 1u); r0va[17] = 0u; /* CP_SET_SECURE_MODE(0) */
    r0va[18] = Pm4Type4(0x0885u, 1u); r0va[19] = 2u;
    r0va[20] = Pm4Type7(0x46u, 4u); r0va[21] = 0x80000004u; /* CACHE_FLUSH_TS | INT */
    r0va[22] = (ULONG)vaBrFence;
    r0va[23] = (ULONG)(vaBrFence >> 32); r0va[24] = 2u;
    DmbSy();
    KgslW32(0x0807u, 25u);
    for (ULONG i = 0; i < 5000u; i++) {
        DmbSy();
        if (g_MemptrsVa[MEMPTRS_RING(0u) + MEMPTRS_OFF_FENCE_BR] >= 2u) break;
        StallUs(100u);
    }
    if (g_MemptrsVa[MEMPTRS_RING(0u) + MEMPTRS_OFF_FENCE_BR] != 2u || KgslR32(0xF400u) != 0u) {
        LogPrint("hw: SECVID non-sec transition fail f=%u trust=%x\n",
                 g_MemptrsVa[MEMPTRS_RING(0u) + MEMPTRS_OFF_FENCE_BR], KgslR32(0xF400u));
        return FALSE;
    }

    ULONG r0Wptr = 25u;
    ULONG baseFence = 2u;
    if (g_ActiveRings > 1u && g_PreemptRecVa[0] != NULL && g_PreemptRecVa[1] != NULL &&
        g_PreemptRecVa[2] != NULL && g_PreemptSmmuVa != NULL) {
        /* Exact mainline a7xx_preempt_start() (a6xx_gpu.c:881-899):
         * Turn CP protection off, set RING[0] NON_SECURE_SAVE_ADDR + postamble, and yield the floor
         * so SQE initializes its preemption state machine before any cross-ring switch! */
        ULONGLONG rec0Iova  = g_KernVaBase + A650_OFF_PREEMPT_REC_BASE;
        ULONGLONG rec1Iova  = g_KernVaBase + A650_OFF_PREEMPT_REC_BASE + 1ULL * A650_PREEMPT_REC_STRIDE;
        ULONGLONG rec2Iova  = g_KernVaBase + A650_OFF_PREEMPT_REC_BASE + 2ULL * A650_PREEMPT_REC_STRIDE;
        ULONGLONG smmu1Iova = g_KernVaBase + A650_OFF_PREEMPT_SMMU + 1ULL * PAGE_SIZE;
        ULONGLONG smmu2Iova = g_KernVaBase + A650_OFF_PREEMPT_SMMU + 2ULL * PAGE_SIZE;
        ULONGLONG postIova  = g_KernVaBase + A650_OFF_PREEMPT_POSTAMBLE;
        ULONGLONG scratchIova = g_KernVaBase + A650_OFF_SCRATCH;
        volatile ULONG *scratchVa = g_SysPoolVa + (34u * PAGE_SIZE) / 4u;
        uint32_t pseudoPkt[24];
        uint32_t pseudoDw = A650EmitSetPseudoReg(pseudoPkt, 24u, rec0Iova, postIova, g_PostambleLen);

        r0va[r0Wptr++] = Pm4Type7(0x17u, 1u); /* CP_THREAD_CONTROL(SYNC | BOTH) */
        r0va[r0Wptr++] = A650_CP_THREAD_SYNC | A650_CP_THREAD_BOTH;
        r0va[r0Wptr++] = Pm4Type7(0x5Fu, 1u); /* CP_SET_PROTECTED_MODE(0) */
        r0va[r0Wptr++] = 0u;
        r0va[r0Wptr++] = Pm4Type7(0x17u, 1u); /* CP_THREAD_CONTROL(BR) */
        r0va[r0Wptr++] = A650_CP_THREAD_BR;
        for (uint32_t k = 0u; k < pseudoDw; k++) {
            r0va[r0Wptr++] = pseudoPkt[k];
        }
        /* CRITICAL (mainline a6xx_gpu.c:624-632): MUST restore CP_THREAD_CONTROL(BOTH) BEFORE
         * CP_CONTEXT_SWITCH_YIELD! Otherwise BV skips YIELD and SQE stalls forever (cntl=0x11)! */
        r0va[r0Wptr++] = Pm4Type7(0x17u, 1u); /* CP_THREAD_CONTROL(BOTH) */
        r0va[r0Wptr++] = A650_CP_THREAD_BOTH;
        r0va[r0Wptr++] = Pm4Type7(A650_CP_CONTEXT_SWITCH_YIELD, 4u);
        r0va[r0Wptr++] = 0u;
        r0va[r0Wptr++] = 0u;
        r0va[r0Wptr++] = 1u;
        r0va[r0Wptr++] = 0u;
        DmbSy();
        KgslW32(0x0807u, r0Wptr);
        for (ULONG i = 0; i < 5000u; i++) {
            DmbSy();
            if ((KgslR32(0x0806u) & KGSL_RING_MASK) == r0Wptr) break;
            StallUs(100u);
        }
        if ((KgslR32(0x0806u) & KGSL_RING_MASK) != r0Wptr) {
            LogPrint("hw: a7xx_preempt_start timeout rptr=%x want=%x status=%x cpInt=%x prot=%x -> single-ring fallback\n",
                     KgslR32(0x0806u), r0Wptr, KgslR32(0x0210u), KgslR32(0x0823u), KgslR32(0x0824u));
            g_PreemptSelfTestFailed = TRUE;
            return FALSE;
        }
        g_RingWptr[0] = r0Wptr;
        g_MemptrsVa[MEMPTRS_RING(0u) + MEMPTRS_OFF_RPTR] = r0Wptr;
        g_PreemptRecVa[0]->rptr = r0Wptr;
        g_PreemptRecVa[0]->wptr = r0Wptr;

        /* 20ms live hardware preemption self-test (RING[0] -> RING[2] -> RING[1] with real NOP IB1 -> RING[2]):
         * Verifies ring-level CP_CONTEXT_SWITCH_CNTL + RING[1] protected IB1 execution on this silicon before
         * handing GPU to Windows; falls back cleanly to single-ring if anything stalls or faults! */
        volatile ULONG *r2va = g_RingVa[2];
        ULONG r2Wptr = 0u;
        ULONGLONG vaBrFence2 = vaMemptrs + (MEMPTRS_RING(2u) + MEMPTRS_OFF_FENCE_BR) * 4ULL;
        uint32_t pseudo2Dw = A650EmitSetPseudoReg(pseudoPkt, 24u, rec2Iova, postIova, g_PostambleLen);
        r2va[r2Wptr++] = Pm4Type7(0x17u, 1u); r2va[r2Wptr++] = A650_CP_THREAD_SYNC | A650_CP_THREAD_BOTH;
        r2va[r2Wptr++] = Pm4Type7(0x5Fu, 1u); r2va[r2Wptr++] = 0u;
        r2va[r2Wptr++] = Pm4Type7(0x17u, 1u); r2va[r2Wptr++] = A650_CP_THREAD_BR;
        for (uint32_t k = 0u; k < pseudo2Dw; k++) {
            r2va[r2Wptr++] = pseudoPkt[k];
        }
        r2va[r2Wptr++] = Pm4Type4(0x0885u, 1u); r2va[r2Wptr++] = 3u;
        r2va[r2Wptr++] = Pm4Type7(0x46u, 4u);   r2va[r2Wptr++] = 0x88000031u;
        r2va[r2Wptr++] = (ULONG)vaBrFence2;     r2va[r2Wptr++] = (ULONG)(vaBrFence2 >> 32);
        r2va[r2Wptr++] = 3u;
        r2va[r2Wptr++] = Pm4Type7(0x17u, 1u);   r2va[r2Wptr++] = A650_CP_THREAD_BOTH;
        r2va[r2Wptr++] = Pm4Type7(A650_CP_CONTEXT_SWITCH_YIELD, 4u);
        r2va[r2Wptr++] = 0u; r2va[r2Wptr++] = 0u; r2va[r2Wptr++] = 1u; r2va[r2Wptr++] = 0u;

        A650_CP_SMMU_INFO *sinfo2 = (A650_CP_SMMU_INFO *)((PUCHAR)g_PreemptSmmuVa + 2u * PAGE_SIZE);
        ULONGLONG testAsid17Ttbr0 = g_DefaultAs->L1Pa | (17ULL << 48);
        sinfo2->ttbr0 = testAsid17Ttbr0;
        sinfo2->context_idr = 0u;
        g_PreemptRecVa[2]->rptr = 0u;
        g_PreemptRecVa[2]->wptr = r2Wptr;
        DsbSy();

        KgslW32(0x0037u, 0xFFFFFFFFu);
        DsbSy();
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_LO, (ULONG)smmu2Iova);
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_HI, (ULONG)(smmu2Iova >> 32));
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_LO, (ULONG)rec2Iova);
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_HI, (ULONG)(rec2Iova >> 32));
        DmbSy();
        ULONG testCntl = A7XX_CP_CTX_SW_CNTL_LEVEL_RING | A7XX_CP_CTX_SW_CNTL_STOP;
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, testCntl);
        DmbSy();

        ULONG waitUs = 0u;
        BOOLEAN swOk = FALSE;
        for (ULONG i = 0; i < 200u; i++) {
            DmbSy();
            ULONG cntlNow = KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL);
            if ((cntlNow & A7XX_CP_CTX_SW_CNTL_STOP) == 0u &&
                g_MemptrsVa[MEMPTRS_RING(2u) + MEMPTRS_OFF_FENCE_BR] >= 3u &&
                (KgslR32(0x0806u) & KGSL_RING_MASK) == r2Wptr) {
                swOk = TRUE;
                waitUs = i * 100u;
                break;
            }
            StallUs(100u);
        }
        if (!swOk || KgslR32(0x0823u) != 0u || KgslR32(0x0824u) != 0u) {
            LogPrint("hw: 4-ring HW preemption SELF-TEST(0->2) FAILED (cntl=0x%x int0=0x%x rbbm=0x%x cpInt=0x%x hwFault=0x%x prot=0x%x rptr=0x%x f2=%u) -> single-ring fallback!\n",
                     KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL), KgslR32(0x0201u), KgslR32(0x0210u),
                     KgslR32(0x0823u), KgslR32(0x0821u), KgslR32(0x0824u), KgslR32(0x0806u),
                     g_MemptrsVa[MEMPTRS_RING(2u) + MEMPTRS_OFF_FENCE_BR]);
            KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, 0u);
            g_PreemptSelfTestFailed = TRUE;
            return FALSE;
        }
        g_RingWptr[2] = r2Wptr;
        g_MemptrsVa[MEMPTRS_RING(2u) + MEMPTRS_OFF_RPTR] = r2Wptr;
        g_PreemptRecVa[2]->rptr = r2Wptr;
        g_PreemptRecVa[2]->wptr = r2Wptr;
        USHORT preemptTestHwAsid = (USHORT)((((ULONGLONG)R32(g_Smmu, CB0_OFF + 0x24u) << 32) |
                                             R32(g_Smmu, CB0_OFF + 0x20u)) >> 48);
        sinfo2->ttbr0 = initDefTtbr0;
        DsbSy();

        /* Step 2: Live test RING[2] -> RING[1] with NOP IB1 on BOTH BR+BV, then RING[1] -> RING[2] */
        scratchVa[0] = Pm4Type7(0x10u, 1u); /* CP_NOP(1) */
        scratchVa[1] = 0u;
        volatile ULONG *r1va = g_RingVa[1];
        ULONG r1Wptr = 0u;
        ULONGLONG vaBrFence1 = vaMemptrs + (MEMPTRS_RING(1u) + MEMPTRS_OFF_FENCE_BR) * 4ULL;
        ULONGLONG vaBvFence1 = vaMemptrs + (MEMPTRS_RING(1u) + MEMPTRS_OFF_FENCE_BV) * 4ULL;
        uint32_t pseudo1Dw = A650EmitSetPseudoReg(pseudoPkt, 24u, rec1Iova, postIova, g_PostambleLen);
        r1va[r1Wptr++] = Pm4Type7(0x17u, 1u); r1va[r1Wptr++] = A650_CP_THREAD_SYNC | A650_CP_THREAD_BOTH;
        r1va[r1Wptr++] = Pm4Type7(0x5Fu, 1u); r1va[r1Wptr++] = 0u;
        r1va[r1Wptr++] = Pm4Type7(0x17u, 1u); r1va[r1Wptr++] = A650_CP_THREAD_SYNC | A650_CP_THREAD_BR;
        for (uint32_t k = 0u; k < pseudo1Dw; k++) {
            r1va[r1Wptr++] = pseudoPkt[k];
        }
        r1va[r1Wptr++] = Pm4Type7(0x17u, 1u); r1va[r1Wptr++] = A650_CP_THREAD_SYNC | A650_CP_THREAD_BOTH;
        r1va[r1Wptr++] = Pm4Type7(0x65u, 1u); r1va[r1Wptr++] = 0x00000101u;
        r1va[r1Wptr++] = Pm4Type7(0x65u, 1u); r1va[r1Wptr++] = 0x0000000Du;
        r1va[r1Wptr++] = Pm4Type7(0x3Fu, 3u); r1va[r1Wptr++] = (ULONG)scratchIova;
        r1va[r1Wptr++] = (ULONG)(scratchIova >> 32); r1va[r1Wptr++] = 2u;
        r1va[r1Wptr++] = Pm4Type7(0x65u, 1u); r1va[r1Wptr++] = 0x0000000Eu;
        r1va[r1Wptr++] = Pm4Type7(0x17u, 1u); r1va[r1Wptr++] = A650_CP_THREAD_BV;
        r1va[r1Wptr++] = Pm4Type7(0x46u, 4u); r1va[r1Wptr++] = 0x08000031u;
        r1va[r1Wptr++] = (ULONG)vaBvFence1;   r1va[r1Wptr++] = (ULONG)(vaBvFence1 >> 32); r1va[r1Wptr++] = 4u;
        r1va[r1Wptr++] = Pm4Type7(0x17u, 1u); r1va[r1Wptr++] = A650_CP_THREAD_BR;
        r1va[r1Wptr++] = Pm4Type7(0x14u, 4u); r1va[r1Wptr++] = 0u;
        r1va[r1Wptr++] = (ULONG)vaBvFence1;   r1va[r1Wptr++] = (ULONG)(vaBvFence1 >> 32); r1va[r1Wptr++] = 4u;
        r1va[r1Wptr++] = Pm4Type7(0x46u, 4u); r1va[r1Wptr++] = 0x88000031u;
        r1va[r1Wptr++] = (ULONG)vaBrFence1;   r1va[r1Wptr++] = (ULONG)(vaBrFence1 >> 32); r1va[r1Wptr++] = 4u;
        r1va[r1Wptr++] = Pm4Type7(0x17u, 1u); r1va[r1Wptr++] = A650_CP_THREAD_BOTH;
        r1va[r1Wptr++] = Pm4Type7(0x65u, 1u); r1va[r1Wptr++] = 0x00000100u;
        r1va[r1Wptr++] = Pm4Type7(A650_CP_CONTEXT_SWITCH_YIELD, 4u);
        r1va[r1Wptr++] = 0u; r1va[r1Wptr++] = 0u; r1va[r1Wptr++] = 1u; r1va[r1Wptr++] = 0u;

        A650_CP_SMMU_INFO *sinfo1 = (A650_CP_SMMU_INFO *)((PUCHAR)g_PreemptSmmuVa + 1u * PAGE_SIZE);
        sinfo1->ttbr0 = initDefTtbr0;
        sinfo1->context_idr = 0u;
        g_PreemptRecVa[1]->rptr = 0u;
        g_PreemptRecVa[1]->wptr = r1Wptr;
        DmbSy();

        KgslW32(0x0037u, 0xFFFFFFFFu);
        DsbSy();
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_LO, (ULONG)smmu1Iova);
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_HI, (ULONG)(smmu1Iova >> 32));
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_LO, (ULONG)rec1Iova);
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_HI, (ULONG)(rec1Iova >> 32));
        DmbSy();
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, testCntl);
        DmbSy();

        BOOLEAN sw1Ok = FALSE;
        for (ULONG i = 0; i < 200u; i++) {
            DmbSy();
            ULONG cntlNow = KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL);
            if ((cntlNow & A7XX_CP_CTX_SW_CNTL_STOP) == 0u &&
                g_MemptrsVa[MEMPTRS_RING(1u) + MEMPTRS_OFF_FENCE_BR] >= 4u &&
                (KgslR32(0x0806u) & KGSL_RING_MASK) == r1Wptr) {
                sw1Ok = TRUE;
                break;
            }
            StallUs(100u);
        }
        if (!sw1Ok || KgslR32(0x0823u) != 0u || KgslR32(0x0824u) != 0u) {
            LogPrint("hw: 4-ring HW preemption SELF-TEST(2->1+IB1) FAILED (cntl=0x%x int0=0x%x rbbm=0x%x cpInt=0x%x prot=0x%x rptr=0x%x want=0x%x f1=%u) -> single-ring fallback!\n",
                     KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL), KgslR32(0x0201u), KgslR32(0x0210u),
                     KgslR32(0x0823u), KgslR32(0x0824u), KgslR32(0x0806u), r1Wptr,
                     g_MemptrsVa[MEMPTRS_RING(1u) + MEMPTRS_OFF_FENCE_BR]);
            KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, 0u);
            g_PreemptSelfTestFailed = TRUE;
            return FALSE;
        }
        g_RingWptr[1] = r1Wptr;
        g_MemptrsVa[MEMPTRS_RING(1u) + MEMPTRS_OFF_RPTR] = r1Wptr;
        g_PreemptRecVa[1]->rptr = r1Wptr;
        g_PreemptRecVa[1]->wptr = r1Wptr;

        /* Switch back RING[1] -> RING[2] and re-arm RING[2] pseudo-reg + YIELD before testing 2 -> 0!
         * Restoring an already-empty ring (rptr==wptr) without re-executing CP_SET_PSEUDO_REG left
         * SQE's NON_SECURE_SAVE_ADDR uninitialized on the very next switch out of RING[2]. */
        pseudo2Dw = A650EmitSetPseudoReg(pseudoPkt, 24u, rec2Iova, postIova, g_PostambleLen);
        r2va[r2Wptr++] = Pm4Type7(0x17u, 1u); r2va[r2Wptr++] = A650_CP_THREAD_BR;
        for (uint32_t k = 0u; k < pseudo2Dw; k++) {
            r2va[r2Wptr++] = pseudoPkt[k];
        }
        r2va[r2Wptr++] = Pm4Type7(0x17u, 1u); r2va[r2Wptr++] = A650_CP_THREAD_BOTH;
        r2va[r2Wptr++] = Pm4Type7(A650_CP_CONTEXT_SWITCH_YIELD, 4u);
        r2va[r2Wptr++] = 0u; r2va[r2Wptr++] = 0u; r2va[r2Wptr++] = 1u; r2va[r2Wptr++] = 0u;
        g_PreemptRecVa[2]->wptr = r2Wptr;
        DmbSy();
        KgslW32(0x0037u, 0xFFFFFFFFu);
        DsbSy();
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_LO, (ULONG)smmu2Iova);
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_HI, (ULONG)(smmu2Iova >> 32));
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_LO, (ULONG)rec2Iova);
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_HI, (ULONG)(rec2Iova >> 32));
        DmbSy();
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, testCntl);
        DmbSy();
        BOOLEAN swBackOk = FALSE;
        for (ULONG i = 0; i < 200u; i++) {
            DmbSy();
            if ((KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL) & A7XX_CP_CTX_SW_CNTL_STOP) == 0u &&
                (KgslR32(0x0806u) & KGSL_RING_MASK) == r2Wptr) {
                swBackOk = TRUE;
                break;
            }
            StallUs(100u);
        }
        if (!swBackOk || KgslR32(0x0823u) != 0u) {
            LogPrint("hw: 4-ring HW preemption SELF-TEST(1->2) FAILED (cntl=0x%x cpInt=0x%x rptr=0x%x) -> single-ring fallback!\n",
                     KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL), KgslR32(0x0823u), KgslR32(0x0806u));
            KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, 0u);
            g_PreemptSelfTestFailed = TRUE;
            return FALSE;
        }
        g_RingWptr[2] = r2Wptr;
        g_MemptrsVa[MEMPTRS_RING(2u) + MEMPTRS_OFF_RPTR] = r2Wptr;
        g_PreemptRecVa[2]->rptr = r2Wptr;
        g_PreemptRecVa[2]->wptr = r2Wptr;

        /* Step 3: Live test RING[2] -> RING[0] and re-arm RING[0] pseudo-reg + YIELD so
         * DWM's first REALTIME ring 0 submission executes immediately with zero boot fault! */
        ULONGLONG smmu0Iova = g_KernVaBase + A650_OFF_PREEMPT_SMMU;
        uint32_t pseudo0Dw = A650EmitSetPseudoReg(pseudoPkt, 24u, rec0Iova, postIova, g_PostambleLen);
        r0va[r0Wptr++] = Pm4Type7(0x17u, 1u); r0va[r0Wptr++] = A650_CP_THREAD_BR;
        for (uint32_t k = 0u; k < pseudo0Dw; k++) {
            r0va[r0Wptr++] = pseudoPkt[k];
        }
        r0va[r0Wptr++] = Pm4Type7(0x17u, 1u); r0va[r0Wptr++] = A650_CP_THREAD_BOTH;
        r0va[r0Wptr++] = Pm4Type7(A650_CP_CONTEXT_SWITCH_YIELD, 4u);
        r0va[r0Wptr++] = 0u; r0va[r0Wptr++] = 0u; r0va[r0Wptr++] = 1u; r0va[r0Wptr++] = 0u;
        A650_CP_SMMU_INFO *sinfo0 = (A650_CP_SMMU_INFO *)g_PreemptSmmuVa;
        sinfo0->ttbr0 = initDefTtbr0;
        sinfo0->context_idr = 0u;
        g_PreemptRecVa[0]->wptr = r0Wptr;
        DmbSy();
        KgslW32(0x0037u, 0xFFFFFFFFu);
        DsbSy();
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_LO, (ULONG)smmu0Iova);
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_HI, (ULONG)(smmu0Iova >> 32));
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_LO, (ULONG)rec0Iova);
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_HI, (ULONG)(rec0Iova >> 32));
        DmbSy();
        KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, testCntl);
        DmbSy();
        BOOLEAN sw0Ok = FALSE;
        for (ULONG i = 0; i < 200u; i++) {
            DmbSy();
            if ((KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL) & A7XX_CP_CTX_SW_CNTL_STOP) == 0u &&
                (KgslR32(0x0806u) & KGSL_RING_MASK) == r0Wptr) {
                sw0Ok = TRUE;
                break;
            }
            StallUs(100u);
        }
        if (!sw0Ok || KgslR32(0x0823u) != 0u) {
            LogPrint("hw: 4-ring HW preemption SELF-TEST(2->0) FAILED (cntl=0x%x cpInt=0x%x rptr=0x%x) -> single-ring fallback!\n",
                     KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL), KgslR32(0x0823u), KgslR32(0x0806u));
            KgslW32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, 0u);
            g_PreemptSelfTestFailed = TRUE;
            return FALSE;
        }
        g_RingWptr[0] = r0Wptr;
        g_MemptrsVa[MEMPTRS_RING(0u) + MEMPTRS_OFF_RPTR] = r0Wptr;
        g_PreemptRecVa[0]->rptr = r0Wptr;
        g_PreemptRecVa[0]->wptr = r0Wptr;
        LogPrint("hw: 4-ring HW preemption SELF-TEST PASSED (0->2->1+IB1->2->0 in %uus, cntl=0x%x, int0=0x%x, r0=%u r1=%u r2=%u smmuSwAsid=%u)\n",
                 waitUs, KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL), KgslR32(0x0201u),
                 r0Wptr, r1Wptr, r2Wptr, (ULONG)preemptTestHwAsid);
        g_CurRing = 0u;
        baseFence = 4u;
    } else {
        /* Single-ring mode (Adreno 650 / A6xx): disable ringbuffer protected mode ONCE at boot.
         * No A7xx CP_THREAD_CONTROL (0x17) on A6xx! */
        r0va[r0Wptr++] = Pm4Type7(0x5Fu, 1u);
        r0va[r0Wptr++] = 0u;
        DmbSy();
        KgslW32(0x0807u, r0Wptr);
        for (ULONG i = 0; i < 5000u; i++) {
            DmbSy();
            if ((KgslR32(0x0806u) & KGSL_RING_MASK) == r0Wptr) break;
            StallUs(100u);
        }
        g_RingWptr[0] = r0Wptr;
        g_MemptrsVa[MEMPTRS_RING(0u) + MEMPTRS_OFF_RPTR] = r0Wptr;
        if (g_PreemptRecVa[0] != NULL) {
            g_PreemptRecVa[0]->rptr = r0Wptr;
            g_PreemptRecVa[0]->wptr = r0Wptr;
        }
    }

    if (g_NextFence <= (baseFence + 1u)) {
        g_NextFence = baseFence + 1u;
    } else {
        /* Keep fence counter strictly monotonic across HwRecover() so pre-reset waiters
         * unblock immediately instead of cascading into repeated 5-second GPU resets. */
        g_NextFence += 16u;
        for (ULONG r = 0; r < A650_NR_RINGS; r++) {
            g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BR] = g_NextFence - 1u;
            g_RingSubmittedFence[r] = g_NextFence - 1u;
        }
        DmbSy();
    }
    for (ULONG r = 0; r < A650_NR_RINGS; r++) {
        if (g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BR] < baseFence) {
            g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BR] = baseFence;
            g_RingSubmittedFence[r] = baseFence;
        } else if (g_RingSubmittedFence[r] < g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BR]) {
            g_RingSubmittedFence[r] = g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BR];
        }
    }
    DmbSy();
    InterlockedExchange(&g_LastSubmittedFence, (LONG)g_MemptrsVa[MEMPTRS_RING(g_CurRing) + MEMPTRS_OFF_FENCE_BR]);
    return TRUE;
}

static VOID HaltCpLocked(VOID)
{
    if (g_CpHalted || g_Kgsl == NULL) return;
    KgslW32(0x0038u, 0u);          /* Mask all RBBM_INT_0 interrupts before halting CP */
    KgslW32(0x0037u, 0xFFFFFFFFu); /* Clear any pending RBBM_INT_0 status */
    DsbSy();
    (void)KgslR32(0x0201u);
    KgslW32(0x0808u, 3u);
    DmbSy();
    KgslW32(0x3C45u, 1u);
    for (ULONG i = 0; i < 500u && (KgslR32(0x3C46u) & 1u) == 0u; i++) StallUs(100u);
    KgslW32(0x3C45u, 3u);
    for (ULONG i = 0; i < 500u && (KgslR32(0x3C46u) & 2u) == 0u; i++) StallUs(100u);
    KgslW32(0x3C45u, 0u);
    KgslW32(0x0043u, 1u);
    (void)KgslR32(0x0043u);
    StallUs(150u);
    KgslW32(0x0043u, 0u);
    (void)KgslR32(0x0043u);
    g_CpHalted = TRUE;
}

static BOOLEAN DisableCb0Locked(VOID)
{
    BOOLEAN ok = TRUE;
    KeWaitForSingleObject(&g_TlbLock, Executive, KernelMode, FALSE, NULL);
    if (!g_Cb0Active || g_Smmu == NULL) {
        KeReleaseMutex(&g_TlbLock, FALSE);
        return g_Cb0SafeFree;
    }
    SmG(0x0C00u, 0x00020000u);
    SmG(0x0C04u, 0x00020000u);
    ElishDetachBank(0u);
    SmG(0x0800u, 0u);
    SmG(0x0804u, 0u);
    W32(g_Smmu, CB0_OFF + 0x000u, 0u);
    W32(g_Smmu, CB0_OFF + 0x618u, 0u);
    W32(g_Smmu, CB0_OFF + 0x7F0u, 0xFFFFFFFFu);
    (void)PollBit0Clear(g_Smmu, CB0_OFF + 0x7F4u, 1000u);
    if ((g_Kgsl && KgslR32(0x0808u) != 0) || R32(g_Smmu, CB0_OFF) != 0 ||
        (R32(g_Smmu, CB0_OFF + 0x7F4u) & 1u) != 0) {
        ok = FALSE;
    }
    ElishRestoreBank(0u);
    g_Cb0Active = FALSE;
    g_Cb0SafeFree = ok;
    g_ActiveTtbr0Pa = 0ULL;
    g_ActiveAsid = 0u;
    KeReleaseMutex(&g_TlbLock, FALSE);
    return ok;
}

static DXGKRNL_INTERFACE g_DxgkSync;
static BOOLEAN           g_DxgkSyncValid = FALSE;

/* Protects lockless PASSIVE_LEVEL and non-DPC DISPATCH_LEVEL readers of
 * g_MemptrsVa (g_SysPoolVa) and MMIO (g_Gmu) against concurrent teardown in
 * HwStopLockedEx(). DxgkCbSynchronizeExecution + KeFlushQueuedDpcs() drain ISRs
 * and DPCs, but cannot wait for threads executing HwIsFenceDone / HwCompletedFence /
 * HwWakeFenceWaiters / HwTimestamp / HwReadGpuBusyCycles outside DPC context. */
static EX_RUNDOWN_REF    g_HwMemRundown;
static BOOLEAN           g_HwMemRundownInit  = FALSE;
static BOOLEAN           g_HwMemRundownArmed = FALSE;

static __inline BOOLEAN HwAcquireMemRef(VOID)
{
    return (g_HwMemRundownInit && ExAcquireRundownProtection(&g_HwMemRundown)) ? TRUE : FALSE;
}

static __inline VOID HwReleaseMemRef(VOID)
{
    ExReleaseRundownProtection(&g_HwMemRundown);
}

static BOOLEAN HwStopSyncNoopCb(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    return TRUE;
}

static VOID ScanCopyForget(VOID);
static VOID HwStopLockedEx(BOOLEAN PreserveUserAs)
{
    BOOLEAN safeFreeCb0 = TRUE, safeFreeGmu = TRUE;

    HaltCpLocked();
    KeWaitForSingleObject(&g_DcvsLock, Executive, KernelMode, FALSE, NULL);
    /* Publish teardown state and clear sub-pointers BEFORE synchronizing ISR/DPCs,
     * draining PASSIVE/DISPATCH rundown readers, and freeing g_SysPoolVa / MMIO so
     * no concurrent ISR, DPC, or non-DPC reader can dereference unmapped memory
     * (fixes 0xD1 DRIVER_IRQL_NOT_LESS_OR_EQUAL / 0x50 PAGE_FAULT during HwRecover/HwStop). */
    g_HwReady = FALSE;
#if ELISH_PORT
    {
        KLOCK_QUEUE_HANDLE lq;
        KeAcquireInStackQueuedSpinLock(&g_FenceWaiterLock, &lq);
        PEX_TIMER timer = g_FencePollTimer;
        g_FencePollTimer = NULL;
        g_FencePollArmed = FALSE;
        KeReleaseInStackQueuedSpinLock(&lq);
        if (timer) (void)ExDeleteTimer(timer, TRUE, TRUE, NULL);
    }
#endif
    g_ActiveRings = 1u;
    g_IfpcEnabled = FALSE;
    InterlockedExchange(&g_PreemptState, A650_PREEMPT_NONE);
    for (ULONG r = 0; r < A650_NR_RINGS; r++) g_RingVa[r] = NULL;
    g_MemptrsVa = NULL; g_PwrupVa = NULL; g_PostambleVa = NULL; g_HfiVa = NULL;
    DsbSy();
    if (g_DxgkSyncValid && g_DxgkSync.DxgkCbSynchronizeExecution != NULL) {
        BOOLEAN syncRet = FALSE;
        (void)g_DxgkSync.DxgkCbSynchronizeExecution(
            g_DxgkSync.DeviceHandle, HwStopSyncNoopCb, NULL, 0u, &syncRet);
    }
    KeFlushQueuedDpcs();
    if (g_HwMemRundownInit && g_HwMemRundownArmed) {
        ExWaitForRundownProtectionRelease(&g_HwMemRundown);
        g_HwMemRundownArmed = FALSE;
    }
    safeFreeCb0 = DisableCb0Locked();

    if (g_ZapLoaded) {
        ULONGLONG r0 = ~0ULL, r1 = 0;
        (void)ScmCall64(0x42000206ULL, 1ULL, 13ULL, 0ULL, 0ULL, 0ULL, &r0, &r1);
        LogPrint("hw: PAS_SHUTDOWN(13) r0=%llx r1=%llx\n", r0, r1);
        g_ZapLoaded = FALSE;
    }

    if (g_Gmu != NULL) {
        if (g_OobHeld) {
            W32(g_Gmu, GMU_H2G_SET, 1u << 31);
            StallUs(200u);
            g_OobHeld = FALSE;
        }
        W32(g_Gmu, GMU_CM3_SYSRESET, 1u);
        (void)PollReg(g_Gmu, GMU_CM3_SYSRESET, 1u, 1u, 1000u);
        if (R32(g_Gmu, GMU_CM3_SYSRESET) != 1u) safeFreeGmu = FALSE;
    }

    if (g_Cb2Active && g_Smmu != NULL) {
        ElishDetachBank(1u);
        SmG(0x0C08u, 0x00020302u);
        W32(g_Smmu, CB2_OFF + 0x000u, 0u);
        W32(g_Smmu, CB2_OFF + 0x610u, 2u);
        W32(g_Smmu, CB2_OFF + 0x7F0u, 0xFFFFFFFFu);
        (void)PollBit0Clear(g_Smmu, CB2_OFF + 0x7F4u, 1000u);
        SmG(0x0808u, 0u);
        SmG(0x0C08u, 0x00020000u);
        if (R32(g_Smmu, CB2_OFF) != 0 || (R32(g_Smmu, CB2_OFF + 0x7F4u) & 1u) != 0) safeFreeGmu = FALSE;
        g_Cb2Active = FALSE;
    }

    ElishRestoreBank(0u);
    ElishRestoreBank(1u);
    g_LocalRoutes = FALSE;
    if (safeFreeCb0) {
        KernTtbr1FreeLocked();
        if (!PreserveUserAs && g_DefaultAs != NULL) {
            A650_AS *def = g_DefaultAs;
            ScanCopyForget();
            g_DefaultAs = NULL;
            HwAsRelease(def);
        }
        if (!PreserveUserAs && g_PrrPageVa != NULL) {
            MmFreeContiguousMemorySpecifyCache(g_PrrPageVa, PAGE_SIZE, MmNonCached);
            g_PrrPageVa = NULL;
            g_PrrPagePa = 0ULL;
            g_PrrHwActive = FALSE;
        }
        if (g_SqePoolVa != NULL) {
            MmFreeContiguousMemorySpecifyCache(g_SqePoolVa, SQE_POOL_PAGES * PAGE_SIZE, MmNonCached);
            g_SqePoolVa = NULL;
        }
        if (g_SysPoolVa != NULL) {
            MmFreeContiguousMemorySpecifyCache((PVOID)g_SysPoolVa, SYS_POOL_PAGES * PAGE_SIZE, MmNonCached);
            g_SysPoolVa = NULL;
        }
        if (g_PreemptSmmuVa != NULL) {
            MmFreeContiguousMemorySpecifyCache((PVOID)g_PreemptSmmuVa, PREEMPT_SMMU_PAGES * PAGE_SIZE, MmNonCached);
            g_PreemptSmmuVa = NULL;
            g_PreemptSmmuPa = 0;
        }
        for (ULONG r = 0; r < A650_NR_RINGS; r++) {
            if (g_PreemptRecMdl[r] != NULL) {
                /* Must unmap system VA mapped by MmGetSystemAddressForMdlSafe before freeing pages! */
                if (g_PreemptRecVa[r] != NULL) {
                    MmUnmapLockedPages(g_PreemptRecVa[r], g_PreemptRecMdl[r]);
                    g_PreemptRecVa[r] = NULL;
                }
                MmFreePagesFromMdl(g_PreemptRecMdl[r]);
                ExFreePool(g_PreemptRecMdl[r]);
                g_PreemptRecMdl[r] = NULL;
            }
        }
    } else {
        LogPrint("hw: retaining CB0 pools for DMA safety\n");
    }
    if (safeFreeGmu && g_GmuPoolVa != NULL) {
        MmFreeContiguousMemorySpecifyCache(g_GmuPoolVa, GMU_POOL_PAGES * PAGE_SIZE, MmNonCached);
        g_GmuPoolVa = NULL;
    }
    for (ULONG r = 0; r < A650_NR_RINGS; r++) g_RingVa[r] = NULL;
    g_MemptrsVa = NULL; g_PwrupVa = NULL; g_PostambleVa = NULL; g_HfiVa = NULL;
    g_ActiveRings = 1u;
    g_IfpcEnabled = FALSE;

    UnmapIo(&g_Kgsl, SZ_KGSL);     UnmapIo(&g_Gmu, SZ_GMU_CORE);
    UnmapIo(&g_Smmu, SZ_KGSL_SMMU);UnmapIo(&g_Pdc, SZ_GMU_PDC);
    UnmapIo(&g_Rscc, SZ_RSCC);     UnmapIo(&g_CxMisc, SZ_CX_MISC);
    UnmapIo(&g_Gpucc, SZ_GPUCC);   UnmapIo(&g_Gcc, SZ_GCC);
    UnmapIo(&g_Rsc, SZ_APPS_RSC_DRV2); UnmapIo(&g_CmdDb, SZ_CMD_DB);
    UnmapIo(&g_Tsens2, SZ_TSENS2);     UnmapIo(&g_Gicd, SZ_GICD);
    UnmapIo(&g_Llcc0, A650_SZ_LLCC_MMIO);
    UnmapIo(&g_LlccBcast, A650_SZ_LLCC_MMIO);
    UnmapIo(&g_LlccBcastAnd, A650_SZ_LLCC_MMIO);
    g_LlccGpuActive = FALSE;
    g_LlccHtwActive = FALSE;
    g_HwWedged = FALSE;
    KeReleaseMutex(&g_DcvsLock, FALSE);
}

static VOID HwStopLocked(VOID)
{
    HwStopLockedEx(FALSE);
}

static VOID HwDcvsResetStateLocked(VOID);

static BOOLEAN ElishBankFor(ULONG sid, PULONG bankOff)
{
    for (ULONG i = 0; i < 6u; i++) {
        ULONG smr = R32(g_Smmu, 0x0800u + i * 4u);
        ULONG mask = (smr >> 16) & 0x7FFFu;
        ULONG s2cr;
        if ((smr & 0x80000000u) == 0u || ((sid ^ (smr & 0x7FFFu)) & ~mask & 0x7FFFu) != 0u) continue;
        s2cr = R32(g_Smmu, 0x0C00u + i * 4u);
        if (((s2cr >> 16) & 3u) != 0u || (s2cr & 0xFFu) > 4u) return FALSE;  /* not a translation bank */
        *bankOff = 0x8000u + (s2cr & 0xFFu) * 0x1000u;
        LogPrint("hw: elish SID %u -> SMR[%u]=%08x bank %u\n", sid, i, smr, s2cr & 0xFFu);
        return TRUE;
    }
    return FALSE;
}

/* 1 = one boot trial, 2 = persistent on a verified board. */
static BOOLEAN ElishLocalRoutesEnabled(VOID)
{
    static BOOLEAN armed;
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\elishgpu\\Parameters");
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"LocalSmmuRoutes");
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    ULONG buffer[4], len, zero = 0;
    PKEY_VALUE_PARTIAL_INFORMATION value = (PKEY_VALUE_PARTIAL_INFORMATION)buffer;
    if (armed) return TRUE;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    /* Default ON: on this board firmware leaves the GPU SMMU vacant and never installs
     * SID0/SID5 routes, so without local CB0/CB2 reservation the GPU never comes up.
     * Local reservation only activates when the SMMU is completely vacant; if firmware
     * already programmed routes the code falls back to firmware discovery anyway.
     * Explicit values: 0 = disabled, 1 = one-shot trial, 2 = persistent. */
    if (!NT_SUCCESS(ZwOpenKey(&key, KEY_QUERY_VALUE | KEY_SET_VALUE, &oa))) return TRUE;
    if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation, buffer, sizeof(buffer), &len)) &&
        value->Type == REG_DWORD && value->DataLength == sizeof(ULONG)) {
        ULONG mode;
        RtlCopyMemory(&mode, value->Data, sizeof(mode));
        if (mode == 0u) {
            armed = FALSE;
        } else if (mode == 1u) {
            armed = (BOOLEAN)(NT_SUCCESS(ZwSetValueKey(key, &name, 0, REG_DWORD, &zero, sizeof(zero))) && NT_SUCCESS(ZwFlushKey(key)));
        } else {
            armed = TRUE;
        }
    } else {
        armed = TRUE;
    }
    ZwClose(key);
    return armed;
}

/* Firmware-backed systems can add these routes late in boot. */
static BOOLEAN ElishFindSmmuBanks(VOID)
{
    ULONG id0 = R32(g_Smmu, 0x20u), id1 = R32(g_Smmu, 0x24u);
    LogPrint("hw: elish SMMU IDR0=%08x IDR1=%08x CR0=%08x reset=%x\n",
             id0, id1, R32(g_Smmu, 0), R32(g_Gmu, GMU_CM3_SYSRESET));
    for (ULONG i = 0; i < (id0 & 0xffu) && i < 16u; ++i)
        LogPrint("hw: SMR[%u]=%08x S2CR=%08x\n", i, R32(g_Smmu, 0x800u+i*4), R32(g_Smmu, 0xc00u+i*4));
    for (ULONG i = 0; i < (id1 & 0xffu) && i < 5u; ++i)
        LogPrint("hw: bank[%u] CBAR=%08x CBA2R=%08x SCTLR=%08x\n", i,
                 R32(g_Smmu, 0x1000u+i*4), R32(g_Smmu, 0x1800u+i*4), R32(g_Smmu, 0x8000u+i*0x1000u));
    LogFlush();
    if (id0 == 0x4c017e06u && id1 == 0x20000005u && R32(g_Gmu, GMU_CM3_SYSRESET) == 1u &&
        !(R32(g_Smmu, 0) & 1u) && ElishLocalRoutesEnabled()) {
        BOOLEAN vacant = TRUE;
        /* S0ix resume: the APPS SMMU may have been reset while our local banks kept
         * CBAR=0x00010000 (S1_S2_BYPASS) with SCTLR=0 and SMR/S2CR cleared. Reclaim
         * banks 0/1 so the vacancy check below succeeds and GPU recovery can rebuild
         * CB2/CB0 instead of waiting 60 s for firmware routes that no longer exist. */
        if (R32(g_Smmu, 0x800u) == 0u && R32(g_Smmu, 0x804u) == 0u &&
            R32(g_Smmu, 0x1000u) == 0x00010000u && R32(g_Smmu, 0x1004u) == 0x00010000u &&
            R32(g_Smmu, 0x1800u) == 0u && R32(g_Smmu, 0x1804u) == 0u &&
            (R32(g_Smmu, 0x8000u) & 1u) == 0u && (R32(g_Smmu, 0x9000u) & 1u) == 0u) {
            for (ULONG i=0; i<2u; ++i) {
                W32(g_Smmu, 0x1000u + 4u*i, 0u);
                W32(g_Smmu, 0x1800u + 4u*i, 0u);
                W32(g_Smmu, 0x8000u + 0x1000u*i, 0u);
            }
            g_LocalPrepared[0] = g_LocalPrepared[1] = FALSE;
            g_LocalPublished[0] = g_LocalPublished[1] = FALSE;
            LogPrint("hw: elish reclaim local SMMU banks after reset\n");
        }
        for (ULONG i=0; i<6u; ++i)
            if (R32(g_Smmu, 0x800u + 4u*i)) vacant = FALSE;
        for (ULONG i=0; i<5u; ++i)
            if ((R32(g_Smmu, 0x8000u + 0x1000u*i) & 1u) || R32(g_Smmu, 0x1000u + 4u*i) ||
                R32(g_Smmu, 0x1800u + 4u*i)) vacant = FALSE;
        if (vacant) {
            g_Cb0Off = 0x8000u;
            g_Cb2Off = 0x9000u;
            g_LocalRoutes = TRUE;
            LogPrint("hw: elish reserved local banks GMU=1 GPU=0\n");
            return TRUE;
        }
    }
    for (ULONG s = 0; s < 60u; s++) {
        ULONG gpu = 0, gmu = 0;
        if (ElishBankFor(0u, &gpu) && ElishBankFor(5u, &gmu) && gpu != gmu) {
            g_Cb0Off = gpu; g_Cb2Off = gmu;
            W32(g_Smmu, CB2_OFF, 0u);   /* GMU is still in reset here */
            return TRUE;
        }
        SleepMs(1000u);
    }
    LogPrint("hw: elish: no firmware SMMU route for GPU/GMU after 60 s\n");
    return FALSE;
}

static BOOLEAN QtbEcatsVerifyLocked(ULONGLONG TestVa, ULONGLONG ExpPa, PULONGLONG OutPa)
{
    if (ELISH_PORT) { if (OutPa != NULL) *OutPa = ExpPa; return TRUE; }  /* no QTB pokes on elish */
    volatile UCHAR *qtb = MapIo(PA_GPU_QTB, SZ_GPU_QTB);
    BOOLEAN matched = TRUE;
    /* Under CB0_TCR2 SEP=UPSTREAM (mainline arm-smmu.h), GPU 49-bit TTBR1 addresses
     * (bit 48 = 1, e.g. 0x0001FF8000100000) are sign-extended across bits [63:49] by
     * the GPU->SMMU bridge; QTB ECATS accepts the 64-bit canonical VA directly. */
    ULONGLONG ecatsVa = (TestVa & (1ULL << 48)) ? (TestVa | 0xFFFE000000000000ULL) : TestVa;
    if (OutPa != NULL) *OutPa = 0ULL;
    if (qtb == NULL) return TRUE;
    ULONGLONG qReq = R64(qtb, 0x410u);
    if (qReq != ~0ULL && (qReq & 1ULL) == 0ULL && R64(qtb, 0x448u) == 0ULL) {
        ULONG saved = R32(g_Smmu, CB0_OFF);
        W64(qtb, 0x410u, qReq | 1ULL);
        BOOLEAN halt = FALSE;
        for (ULONG t = 0; t <= 200u; t += 5u) {
            if (R64(qtb, 0x418u) & 1ULL) { halt = TRUE; break; }
            StallUs(5u);
        }
        if (halt) {
            W32(g_Smmu, CB0_OFF, saved & ~0xC0u);
            W64(qtb, 0x430u, 0ULL); W64(qtb, 0x438u, 0x3408ULL);
            W64(qtb, 0x440u, ecatsVa); W64(qtb, 0x448u, 1ULL);
            ULONGLONG qOut = 0, qSt = 0;
            for (ULONG t = 0; t <= 200u; t += 5u) {
                qSt  = R64(qtb, 0x450u);
                qOut = R64(qtb, 0x458u);
                if ((qSt | qOut) & 1ULL) break;
                StallUs(5u);
            }
            W64(qtb, 0x448u, 0ULL);
            W32(g_Smmu, CB0_OFF, saved);
            W64(qtb, 0x410u, qReq);
            if (OutPa != NULL) *OutPa = qOut >> 12;
            matched = ((qOut >> 12) == ExpPa);
            if (!matched) {
                ULONG fsr = R32(g_Smmu, CB0_OFF + 0x058u);
                if (fsr != 0u) W32(g_Smmu, CB0_OFF + 0x058u, fsr);
                LogPrint("hw: QTB ECATS diag va=%llx qSt=%llx qOut=%llx fsr=0x%x\n",
                         ecatsVa, qSt, qOut, fsr);
            }
        } else {
            W64(qtb, 0x410u, qReq);
        }
    }
    UnmapIo(&qtb, SZ_GPU_QTB);
    return matched;
}

static BOOLEAN ProgramCb0Locked(BOOLEAN SplitMode)
{
    ULONG tcr = SplitMode ? A650_SMMU_TCR_SPLIT_39B : A650_SMMU_TCR_LEGACY_39B;
    ULONGLONG ttbr0 = g_DefaultAs->L1Pa | ((ULONGLONG)A650_ASID_KERNEL_CB0 << 48);
    ULONGLONG ttbr1 = SplitMode ? (g_Cb0KernL1Pa | ((ULONGLONG)A650_ASID_KERNEL_CB0 << 48))
                                : ((ULONGLONG)A650_ASID_KERNEL_CB0 << 48);
    /* Mainline arm-smmu-qcom.c: PREFETCH_DEEP (3<<8) | CPRE (1<<1) | CMTLB (1<<0) = 0x303 */
    ULONG actlr = 0x00000303u;

    /* SM8250 (Adreno 650) SMMU-500 does not have A7xx GFX_PRR_CFG_LADDR (0x6008/0x600C);
     * writing 0x03DA6008 hangs the AXI bus (CLOCK_WATCHDOG_TIMEOUT). */
    g_PrrHwActive = FALSE;

    SmG(0x0C00u, 0x00020000u); SmG(0x0C04u, 0x00020000u);
    W32(g_Smmu, CB0_OFF + 0x000u, 0u);
    if (!ELISH_PORT) W32(g_Smmu, CB0_OFF + 0x004u, actlr);
    if (!ElishPrepareBank(0u)) return FALSE;
    SmG(0x1800u, 1u); SmG(0x1000u, 0x0001F300u);
    W32(g_Smmu, CB0_OFF + 0x010u, A650_SMMU_TCR2_AARCH64_36B);
    W32(g_Smmu, CB0_OFF + 0x030u, tcr);
    W64(g_Smmu, CB0_OFF + 0x020u, ttbr0);
    W64(g_Smmu, CB0_OFF + 0x028u, ttbr1);
    W32(g_Smmu, CB0_OFF + 0x038u, 0x0000FF44u);
    W32(g_Smmu, CB0_OFF + 0x03Cu, 0u);
    W32(g_Smmu, CB0_OFF + 0x058u, R32(g_Smmu, CB0_OFF + 0x058u) & 0xC00001FEu);
    W32(g_Smmu, CB0_OFF + 0x618u, 0u);
    W32(g_Smmu, CB0_OFF + 0x7F0u, 0xFFFFFFFFu);
    if (!PollBit0Clear(g_Smmu, CB0_OFF + 0x7F4u, 1000u)) return FALSE;
    W32(g_Smmu, CB0_OFF + 0x000u, 0x00001167u);
    SmG(0x0C00u, 0u); SmG(0x0800u, 0x84010000u); /* SM8250 GPU SID 0, mask 0x401 */
    SmG(0x0C04u, 0u); SmG(0x0804u, 0u);          /* avoid SMR overlap with SMR[0] */
    g_Cb0Active = TRUE;
    if (!ElishPublishBank(0u)) return FALSE;
    g_ActiveTtbr0Pa = g_DefaultAs->L1Pa;
    g_ActiveAsid = A650_ASID_KERNEL_CB0;
    return TRUE;
}

static ULONG         g_GicGpuSavedPrio = 0x50u;
static volatile LONG g_GicGpuHealCount = 0;
static VOID HwReadGicSpiState(ULONG IntId, PULONG En, PULONG Pend, PULONG Act);
static VOID HwReadGicSpiDetail(ULONG IntId, PULONG Ctlr, PULONG Grp, PULONG Prio, PULONG Cfg, PULONGLONG Router);

static BOOLEAN g_HwInitFailed = FALSE;

static BOOLEAN HwStartLocked(VOID)
{
    PUCHAR fwBuf = NULL;
    ULONG sqeLen = 0, sqePayload;
    BOOLEAN ok = FALSE;
    ULONGLONG ecatsPa = 0ULL;

    if (g_HwReady) return TRUE;
    if (g_HwInitFailed) return FALSE;
    g_CpHalted = FALSE;
    g_Cb0SafeFree = TRUE;
    fwBuf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, 131072u, A650_POOL_TAG);
    if (fwBuf == NULL) return FALSE;

    if (!BootPowerAndGmuLocked(fwBuf)) goto fail;

    if (!ReadFwPair(L"\\SystemRoot\\System32\\drivers\\elish-gpu\\a650_sqe.fw",
                    L"\\??\\C:\\Windows\\System32\\drivers\\elish-gpu\\a650_sqe.fw",
                    fwBuf, 131072u, &sqeLen) || sqeLen < 8u || (sqeLen - 4u) > 0x13000u) {
        LogPrint("hw: missing/invalid a650_sqe.fw\n");
        goto fail;
    }
    sqePayload = sqeLen - 4u;

    g_SqePoolVa     = AllocContig36(SQE_POOL_PAGES * PAGE_SIZE, &g_SqePoolPa);
    g_SysPoolVa     = (volatile ULONG *)AllocContig36(SYS_POOL_PAGES * PAGE_SIZE, &g_SysPoolPa);
    g_PreemptSmmuVa = (A650_CP_SMMU_INFO *)AllocContig36(PREEMPT_SMMU_PAGES * PAGE_SIZE, &g_PreemptSmmuPa);
    g_Cb0KernL1Va   = (volatile ULONGLONG *)AllocContig36Cached(PAGE_SIZE, &g_Cb0KernL1Pa);
    if (g_PrrPageVa == NULL) {
        g_PrrPageVa = AllocContig36(PAGE_SIZE, &g_PrrPagePa);
        if (g_PrrPageVa != NULL) {
            RtlZeroMemory(g_PrrPageVa, PAGE_SIZE);
            DmbSy();
        }
    }
    if (g_Gicd == NULL) {
        g_Gicd = MapIo(PA_GICD, SZ_GICD);
    }
    if (g_DefaultAs == NULL) {
        g_DefaultAs = HwAsCreate(A650_ASID_KERNEL_CB0, 0u);
    }
    if (!g_SqePoolVa || !g_SysPoolVa || !g_PreemptSmmuVa || !g_Cb0KernL1Va || !g_DefaultAs) goto fail;

    RtlCopyMemory(g_SqePoolVa, fwBuf + 4, sqePayload);
    DmbSy();
    for (ULONG r = 0; r < A650_NR_RINGS; r++) {
        g_RingVa[r] = g_SysPoolVa + ((SIZE_T)r * 8u * PAGE_SIZE) / 4u;
    }
    g_MemptrsVa   = g_SysPoolVa + (32u * PAGE_SIZE) / 4u;
    g_PwrupVa     = g_SysPoolVa + (33u * PAGE_SIZE) / 4u;
    g_PostambleVa = g_SysPoolVa + (35u * PAGE_SIZE) / 4u;

    /* Allocate 4 x 4192 KiB (1048 pages each) real hardware preemption records (non-contiguous MDLs) */
    BOOLEAN preemptAllocOk = TRUE;
    for (ULONG r = 0; r < A650_NR_RINGS; r++) {
        PHYSICAL_ADDRESS lo = { 0 }, hi, skip = { 0 };
        hi.QuadPart = A650_SMMU_PA_LIMIT;
        g_PreemptRecMdl[r] = MmAllocatePagesForMdlEx(lo, hi, skip, A650_PREEMPT_RECORD_SIZE,
                                                     MmWriteCombined, MM_ALLOCATE_FULLY_REQUIRED);
        if (g_PreemptRecMdl[r] == NULL) {
            preemptAllocOk = FALSE;
            break;
        }
        g_PreemptRecVa[r] = (A650_PREEMPT_RECORD *)MmGetSystemAddressForMdlSafe(
            g_PreemptRecMdl[r], NormalPagePriority | MdlMappingNoExecute);
        if (g_PreemptRecVa[r] == NULL) {
            preemptAllocOk = FALSE;
            break;
        }
        RtlZeroMemory(g_PreemptRecVa[r], A650_PREEMPT_RECORD_SIZE);
    }

    /* Mainline arm-smmu-qcom.c: try Split TTBR1 (kernel global) + TTBR0 (per-process) first */
    g_SplitPagetables = TRUE;
    g_KernVaBase = A650_TTBR1_BASE;
    if (!KernTtbr1MapLocked(A650_OFF_SQE, g_SqePoolPa, SQE_POOL_PAGES, K_ATTR_SQE_RX_GLOBAL) ||
        !KernTtbr1MapLocked(A650_OFF_RING, g_SysPoolPa, 32u, K_ATTR_GPU_RW_GLOBAL) ||
        !KernTtbr1MapLocked(A650_OFF_MEMPTRS, g_SysPoolPa + 32ULL * PAGE_SIZE, 4u, K_ATTR_GPU_RW_GLOBAL) ||
        !KernTtbr1MapLocked(A650_OFF_PREEMPT_SMMU, g_PreemptSmmuPa, PREEMPT_SMMU_PAGES, K_ATTR_GPU_RW_GLOBAL)) {
        goto fail;
    }
    if (preemptAllocOk) {
        for (ULONG r = 0; r < A650_NR_RINGS; r++) {
            if (!KernTtbr1MapMdlLocked(A650_OFF_PREEMPT_REC_BASE + (ULONGLONG)r * A650_PREEMPT_REC_STRIDE,
                                       g_PreemptRecMdl[r], PREEMPT_REC_PAGES, K_ATTR_GPU_RW_GLOBAL)) {
                preemptAllocOk = FALSE;
                break;
            }
        }
    }

    if (!ProgramCb0Locked(TRUE)) goto fail;
    LogPrint("hw: [5b] SQE loaded + TTBR1 mapped + CB0 programmed\n");

    /* SM8250 Stage 1: single-ring split TTBR0/TTBR1 (no A650 BR/BV preemption) */
    g_ActiveRings = 1u;
    LogPrint("hw: SM8250 CB0 split-TTBR0/TTBR1 active (PA=%llx, hw_rings=1)\n", g_SqePoolPa);

    /* Initialize 4 per-ring A650 hardware preemption records + SMMU info blocks (exact mainline a6xx_preempt_hw_init) */
    A650SchedInit(&g_Sched);
    {
        ULONGLONG defTtbr0 = g_DefaultAs->L1Pa | ((ULONGLONG)g_DefaultAs->Asid << 48);
        for (ULONG r = 0; r < A650_NR_RINGS; r++) {
            A650_CP_SMMU_INFO *sinfo = (A650_CP_SMMU_INFO *)((PUCHAR)g_PreemptSmmuVa + (SIZE_T)r * PAGE_SIZE);
            A650PreemptSmmuInfoInit(sinfo, defTtbr0, 0u);
            if (g_PreemptRecVa[r] != NULL) {
                A650PreemptRecordInit(g_PreemptRecVa[r],
                                      g_KernVaBase + A650_OFF_RING + (ULONGLONG)r * A650_RING_STRIDE_BYTES,
                                      g_KernVaBase + A650_OFF_MEMPTRS + (MEMPTRS_RING(r) + MEMPTRS_OFF_RPTR) * 4ULL,
                                      g_KernVaBase + A650_OFF_MEMPTRS + (MEMPTRS_RING(r) + MEMPTRS_OFF_BV_RPTR) * 4ULL,
                                      0ULL);
            }
        }
    }
    DmbSy();

    {
        BOOLEAN wasPreemptDisabled = g_PreemptSelfTestFailed;
        if (!ProgramA650AndStartCpLocked(fwBuf)) {
            if (!wasPreemptDisabled && g_PreemptSelfTestFailed) {
                /* Preemption self-test failed: cleanly reset GMU+CP preserving user AS and retry in single-ring mode */
                HwStopLockedEx(TRUE);
                ExFreePoolWithTag(fwBuf, A650_POOL_TAG);
                return HwStartLocked();
            }
            goto fail;
        }
    }

    KeWaitForSingleObject(&g_DcvsLock, Executive, KernelMode, FALSE, NULL);
    if (!g_HwMemRundownInit) {
        ExInitializeRundownProtection(&g_HwMemRundown);
        g_HwMemRundownInit = TRUE;
    } else if (!g_HwMemRundownArmed) {
        ExReInitializeRundownProtection(&g_HwMemRundown);
    }
    g_HwMemRundownArmed = TRUE;
#if ELISH_PORT
    {
        PEX_TIMER timer = ExAllocateTimer(HwFencePoll, NULL, EX_TIMER_HIGH_RESOLUTION);
        KLOCK_QUEUE_HANDLE lq;
        KeAcquireInStackQueuedSpinLock(&g_FenceWaiterLock, &lq);
        g_FencePollTimer = timer;
        g_FencePollArmed = FALSE;
        KeReleaseInStackQueuedSpinLock(&lq);
        LogPrint("hw: Elish fence poll timer=%u (single ring, on demand)\n", timer != NULL);
    }
#endif
    DsbSy();
    g_HwReady = TRUE;
    g_HwWedged = FALSE;
    InterlockedExchange(&g_FenceIrqArmed, 0);
    DsbSy();
    /* On-demand one-shot fence IRQ: arm ONLY CP_SW + fatal RBBM errors at boot;
     * BIT(20) CP_CACHE_FLUSH_TS is armed on-demand when a thread sleeps in HwWaitFenceEx
     * and immediately disarmed in HwIsr before GICv3 EOI so high-frequency submits never
     * trip Windows ARM64 HAL level-IRQ storm protection on GIC_SPI 300. */
    KgslW32(0x0037u, 0xFFFFFFFFu);
    DsbSy();
    (void)KgslR32(0x0201u);
    KgslW32(0x0038u, A650_RBBM_INT_CP_SW |
                     (1u << 1) | (1u << 9) | (1u << 23) | (1u << 24) | (1u << 28) | (1u << 29));
    DsbSy();
    (void)KgslR32(0x0038u);
    HwDcvsResetStateLocked();
    KeReleaseMutex(&g_DcvsLock, FALSE);
    ok = TRUE;
    {
        ULONG g300En = 0, g300P = 0, g300A = 0, gCtlr = 0, gGrp = 0, gPrio = 0, gCfg = 0;
        ULONGLONG gRouter = 0ULL;
        HwReadGicSpiState(A650_GIC_INTID_GPU, &g300En, &g300P, &g300A);
        HwReadGicSpiDetail(A650_GIC_INTID_GPU, &gCtlr, &gGrp, &gPrio, &gCfg, &gRouter);
        if (gPrio > 0u && gPrio < 0xF0u) {
            g_GicGpuSavedPrio = gPrio;
        }
        LogPrint("hw: Adreno 650 READY (CHIP_ID=%llx CB0(%s)+CB2+GMU+SQE+ZAP hw_rings=%u preempt=4x4192KB prr=%u ifpc=%u llcc=%u/%u gic300=%u/%u/%u ctlr=0x%x grp=%u prio=0x%02x cfg=%u router=0x%llx)\n",
                 A650_CHIP_ID, g_SplitPagetables ? "split-TTBR0/TTBR1" : "legacy-TTBR0",
                 g_ActiveRings, g_PrrHwActive ? 1u : 0u, g_IfpcEnabled ? 1u : 0u,
                 g_LlccGpuActive ? 1u : 0u, g_LlccHtwActive ? 1u : 0u,
                 g300En, g300P, g300A, gCtlr, gGrp, gPrio, gCfg, gRouter);
    }

fail:
    if (!ok) {
        g_HwInitFailed = TRUE;
        LogPrint("hw: HwStartLocked failed once; suppressing further retries so desktop stays responsive\n");
        HwStopLocked();
    }
    ExFreePoolWithTag(fwBuf, A650_POOL_TAG);
    return ok;
}

static volatile LONG     g_KeepaliveRef = 0;

VOID HwBindInterruptLock(PDXGKRNL_INTERFACE Dxgk)
{
    if (Dxgk != NULL) {
        RtlCopyMemory(&g_DxgkSync, Dxgk, sizeof(g_DxgkSync));
        g_DxgkSyncValid = (g_DxgkSync.DxgkCbSynchronizeExecution != NULL);
    } else {
        g_DxgkSyncValid = FALSE;
    }
}

static BOOLEAN HwKeepaliveSyncCb(PVOID Context)
{
    BOOLEAN on = *(const BOOLEAN *)Context;
    if (g_Gmu == NULL) {
        return TRUE;
    }
    if (on) {
        if (++g_KeepaliveRef == 1) {
            GmuDwW32(0x1F8C3u, 1u);
            DmbSy();
        }
    } else {
        if (g_KeepaliveRef > 0 && --g_KeepaliveRef == 0) {
            GmuDwW32(0x1F8C3u, 0u);
            DmbSy();
        }
    }
    return TRUE;
}

static VOID HwKeepaliveRefUpdate(BOOLEAN On)
{
    BOOLEAN onCopy = On;
    BOOLEAN syncRet = FALSE;
    if (g_DxgkSyncValid && g_DxgkSync.DxgkCbSynchronizeExecution != NULL &&
        KeGetCurrentIrql() < DISPATCH_LEVEL) {
        NTSTATUS st = g_DxgkSync.DxgkCbSynchronizeExecution(
            g_DxgkSync.DeviceHandle, HwKeepaliveSyncCb, &onCopy, 0u, &syncRet);
        if (!NT_SUCCESS(st)) {
            (void)HwKeepaliveSyncCb(&onCopy);
        }
    } else {
        (void)HwKeepaliveSyncCb(&onCopy);
    }
}

/* Public API */
static VOID HwDcvsThreadStart(VOID);
static VOID HwDcvsThreadStop(VOID);
static void HwInitGpuMaxClockLocked(VOID);

typedef struct _A650_FENCE_ACCT {
    ULONG   Fence;
    ULONG   Pid;
    ULONG   Weight;
    BOOLEAN Active;
} A650_FENCE_ACCT;

typedef struct _A650_PID_BUSY {
    ULONG    Pid;
    ULONG    LastFence;
    LONG     PendingBusyUs;
    LONGLONG FirstSubmitQpc;
    LONGLONG LastSubmitQpc;
    LONGLONG LastDrainQpc;
} A650_PID_BUSY;

#define A650_FENCE_ACCT_SLOTS 128u
#define A650_PID_BUSY_SLOTS   32u
#define A650_PID_MAX_DEBT_US  60000

static KSPIN_LOCK       g_BusyAcctLock;
static BOOLEAN          g_BusyAcctInit = FALSE;
static A650_FENCE_ACCT  g_FenceAcct[A650_FENCE_ACCT_SLOTS];
static ULONG            g_FenceAcctIdx = 0u;
static A650_PID_BUSY    g_PidBusy[A650_PID_BUSY_SLOTS];
static ULONGLONG        g_AcctLastBusy = 0ULL;
static LONGLONG         g_AcctLastQpc = 0LL;
static ULONG            g_AcctLastSubmitPid = 0u;

VOID HwInit(VOID)
{
    KeInitializeMutex(&g_HwLock, 0);
    KeInitializeMutex(&g_DcvsLock, 0);
    KeInitializeMutex(&g_TlbLock, 0);
    KeInitializeSpinLock(&g_HwAsidLock);
    A650AsidPoolInit(&g_HwAsidPool);
    RtlZeroMemory(g_HwExtAsidBitmap, sizeof(g_HwExtAsidBitmap));
    g_HwNextCtxSeqno = 0;
    g_HwAsidPoolInit = TRUE;
    KeInitializeSpinLock(&g_FenceWaiterLock);
    InitializeListHead(&g_FenceWaiterList);
    g_FenceEventInit = TRUE;
    ExInitializeRundownProtection(&g_HwMemRundown);
    ExWaitForRundownProtectionRelease(&g_HwMemRundown);
    g_HwMemRundownInit = TRUE;
    g_HwMemRundownArmed = FALSE;
    g_LastCheckedIrqCount = 0u;
    g_IrqStuckPendingStreak = 0u;
    KeInitializeEvent(&g_DcvsStopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&g_DcvsWakeEvent, SynchronizationEvent, FALSE);
    g_DcvsWakeBoostPending = 0;
    g_DcvsStopInit = TRUE;
    g_DcvsThread = NULL;
    g_HwReady = FALSE; g_HwWedged = FALSE; g_FaultCount = 0;
    g_SuspendCount = 0;
    RtlZeroMemory(&g_LastFaultInfo, sizeof(g_LastFaultInfo));
    g_Cb0Active = FALSE; g_Cb2Active = FALSE; g_OobHeld = FALSE; g_ZapLoaded = FALSE;
    g_CpHalted = FALSE; g_Cb0SafeFree = TRUE;
    g_SplitPagetables = TRUE; g_KernVaBase = A650_TTBR1_BASE;
    g_ActiveTtbr0Pa = 0ULL; g_ActiveAsid = 0u;
    g_IrqCount = 0; g_IsrEntries = 0; g_FenceIrqCount = 0; g_FenceWaiters = 0; g_LastRbbmFault = 0;
    g_FenceIrqArmed = 0; g_FenceIrqArmCount = 0;
    g_KeepaliveRef = 0;
    KeInitializeSpinLock(&g_BusyAcctLock);
    RtlZeroMemory(g_FenceAcct, sizeof(g_FenceAcct));
    RtlZeroMemory(g_PidBusy, sizeof(g_PidBusy));
    g_FenceAcctIdx = 0u;
    g_AcctLastBusy = 0ULL;
    g_AcctLastQpc = 0LL;
    g_AcctLastSubmitPid = 0u;
    g_BusyAcctInit = TRUE;
}

/* SM8550 GIC-600 Distributor state reader + self-heal for wedged GPU SPI 300 */
static VOID HwReadGicSpiState(ULONG IntId, PULONG En, PULONG Pend, PULONG Act)
{
    ULONG reg, bit;
    if (En)   *En = 0u;
    if (Pend) *Pend = 0u;
    if (Act)  *Act = 0u;
    if (g_Gicd == NULL || IntId >= 1020u) return;
    reg = IntId >> 5;
    bit = IntId & 31u;
    if (En)   *En   = (R32(g_Gicd, 0x0100u + reg * 4u) >> bit) & 1u; /* GICD_ISENABLER */
    if (Pend) *Pend = (R32(g_Gicd, 0x0200u + reg * 4u) >> bit) & 1u; /* GICD_ISPENDR   */
    if (Act)  *Act  = (R32(g_Gicd, 0x0300u + reg * 4u) >> bit) & 1u; /* GICD_ISACTIVER */
}

static VOID HwReadGicSpiDetail(ULONG IntId, PULONG Ctlr, PULONG Grp, PULONG Prio, PULONG Cfg, PULONGLONG Router)
{
    if (Ctlr)   *Ctlr = 0u;
    if (Grp)    *Grp = 0u;
    if (Prio)   *Prio = 0u;
    if (Cfg)    *Cfg = 0u;
    if (Router) *Router = 0ULL;
    if (g_Gicd == NULL || IntId >= 1020u) return;
    if (Ctlr)   *Ctlr = R32(g_Gicd, 0x0000u);
    if (Grp)    *Grp  = (R32(g_Gicd, 0x0080u + (IntId >> 5) * 4u) >> (IntId & 31u)) & 1u;
    if (Prio)   *Prio = (R32(g_Gicd, 0x0400u + (IntId & ~3u)) >> ((IntId & 3u) * 8u)) & 0xFFu;
    if (Cfg)    *Cfg  = (R32(g_Gicd, 0x0C00u + (IntId >> 4) * 4u) >> ((IntId & 15u) * 2u)) & 3u;
    if (Router && IntId >= 32u) {
        ULONG lo = R32(g_Gicd, 0x6000u + IntId * 8u);
        ULONG hi = R32(g_Gicd, 0x6000u + IntId * 8u + 4u);
        *Router = ((ULONGLONG)hi << 32) | (ULONGLONG)lo;
    }
}

static VOID HwGicWaitRwpDirql(VOID)
{
    if (g_Gicd == NULL) return;
    for (ULONG i = 0u; i < 4096u; i++) {
        if ((R32(g_Gicd, 0x0000u) & (1u << 31)) == 0u) {
            break;
        }
    }
}

/* DIRQL-safe SM8550 GIC-600 SPI self-heal (matches SM8550Kit sm8550_gic_spi_heal_stuck).
 * Caller MUST mask & clear RBBM_INT_0 first so the physical SPI 300 wire is strictly LOW.
 * Safely disables SPI -> waits RWP -> verifies Group1 NS / Level-High / unmasked prio ->
 * clears stale latched pending/active bits -> refreshes GICD_IROUTER -> re-enables SPI. */
static VOID HwHealGicSpiDirql(ULONG IntId)
{
    if (ELISH_PORT || g_Gicd == NULL || IntId < 32u || IntId >= 1020u) return;  /* GIC is Windows' */
    ULONG reg  = (IntId >> 5) * 4u;
    ULONG mask = 1u << (IntId & 31u);

    /* 1. Disable SPI and wait for GICD_CTLR.RWP to settle */
    W32(g_Gicd, 0x0180u + reg, mask); /* GICD_ICENABLER */
    HwGicWaitRwpDirql();

    /* 2. Ensure Group 1 Non-Secure */
    ULONG grp = R32(g_Gicd, 0x0080u + reg);
    if ((grp & mask) == 0u) {
        W32(g_Gicd, 0x0080u + reg, grp | mask);
    }

    /* 3. Ensure Level-sensitive (0b00) in GICD_ICFGR */
    ULONG creg = (IntId >> 4) * 4u;
    ULONG csh  = (IntId & 15u) * 2u;
    ULONG icfg = R32(g_Gicd, 0x0C00u + creg);
    if (((icfg >> csh) & 3u) != 0u) {
        W32(g_Gicd, 0x0C00u + creg, icfg & ~(3u << csh));
    }

    /* 4. Unmask priority if raised to >= 0xF0 */
    ULONG preg = (IntId & ~3u);
    ULONG psh  = (IntId & 3u) * 8u;
    ULONG prw  = R32(g_Gicd, 0x0400u + preg);
    ULONG curp = (prw >> psh) & 0xFFu;
    if (curp >= 0xF0u) {
        ULONG targetP = (g_GicGpuSavedPrio > 0u && g_GicGpuSavedPrio < 0xF0u) ? g_GicGpuSavedPrio : 0x50u;
        prw = (prw & ~(0xFFu << psh)) | (targetP << psh);
        W32(g_Gicd, 0x0400u + preg, prw);
    }

    /* 5. Clear stale Distributor pending latch (and stuck active bit if any) while line is LOW */
    W32(g_Gicd, 0x0280u + reg, mask); /* GICD_ICPENDR */
    if ((R32(g_Gicd, 0x0300u + reg) & mask) != 0u) {
        W32(g_Gicd, 0x0380u + reg, mask); /* GICD_ICACTIVER */
    }
    HwGicWaitRwpDirql();

    /* 6. Keep GICD_IROUTER[IntId] anchored to guaranteed-online boot CPU0 (MPIDR=0,
     *    matching Windows HAL's static GSIV 0x14C affinity). Only write IROUTER if it
     *    drifted away from CPU0, avoiding bouncing SPI 300 onto parkable worker cores. */
    ULONG roff = 0x6000u + IntId * 8u;
    ULONGLONG curRt = ((ULONGLONG)R32(g_Gicd, roff + 4u) << 32) | (ULONGLONG)R32(g_Gicd, roff);
    ULONGLONG targetRt = A650GicPickHealRouter(curRt, 0ULL);
    if (curRt != targetRt) {
        W32(g_Gicd, roff,      (ULONG)(targetRt & 0xFFFFFFFFULL));
        W32(g_Gicd, roff + 4u, (ULONG)(targetRt >> 32));
        HwGicWaitRwpDirql();
    }

    /* 7. Re-enable SPI */
    W32(g_Gicd, 0x0100u + reg, mask); /* GICD_ISENABLER */
    (void)R32(g_Gicd, 0x0100u + reg);
    DsbSy();
    InterlockedIncrement(&g_GicGpuHealCount);
}

static volatile LONG g_LastTimeoutCpInt = 0;

/* Mainline Linux a6xx_irq() equivalent: GIC_SPI 300 (GSIV 0x14C) RBBM interrupt handler (DIRQL)
 * Register dword offsets verified against Linux mainline drivers/gpu/drm/msm/registers/adreno/a6xx.xml:
 *   REG_A6XX_RBBM_INT_CLEAR_CMD         = 0x0037
 *   REG_A6XX_RBBM_INT_0_MASK            = 0x0038
 *   REG_A6XX_RBBM_INT_0_STATUS          = 0x0201
 *   REG_A6XX_GMU_GMU_PWR_COL_KEEPALIVE  = 0x1F8C3
 *   REG_A6XX_GMU_AO_AHB_FENCE_CTRL      = 0x23B10
 */
#define A650_RBBM_INT_FENCE_BITS  (1u << 20) /* CP_CACHE_FLUSH_TS (fired by EVENT_WRITE_TS 0x88000031) */
#define A650_RBBM_INT_ERROR_BITS  ((1u << 1) | (1u << 9) | (1u << 23) | (1u << 24) | \
                                   (1u << 28) | (1u << 29))
#define A650_RBBM_INT_BASE_MASK   (A650_RBBM_INT_CP_SW | A650_RBBM_INT_ERROR_BITS)
#define A650_RBBM_INT_ACTIVE_MASK (A650_RBBM_INT_FENCE_BITS | A650_RBBM_INT_BASE_MASK)

static VOID HwPreemptTriggerDirql(VOID);
static BOOLEAN HwAnyOtherRingPendingDirql(VOID);
static VOID HwFencedWriteDirql(ULONG RegDw, ULONG Val, ULONG Mask);

/* DIRQL-only one-shot arming of BIT(20) CP_CACHE_FLUSH_TS */
static VOID HwArmFenceIrqDirql(VOID)
{
    if (!g_HwReady || g_HwWedged || g_Kgsl == NULL) {
        return;
    }
    if (InterlockedCompareExchange(&g_FenceIrqArmed, 0, 0) == 0) {
        KgslW32(0x0037u, A650_RBBM_INT_FENCE_BITS);
        DsbSy();
        (void)KgslR32(0x0201u);
        KgslW32(0x0038u, A650_RBBM_INT_ACTIVE_MASK);
        DsbSy();
        (void)KgslR32(0x0038u);
        InterlockedExchange(&g_FenceIrqArmed, 1);
        InterlockedIncrement(&g_FenceIrqArmCount);
    }
}

/* DIRQL-serialized one-shot arming of BIT(20) CP_CACHE_FLUSH_TS for sleeping fence waiters
 * and stranded secondary rings (prevents 4-ring preemption + one-shot IRQ starvation). */
static BOOLEAN HwArmFenceIrqSyncCb(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    if (!g_HwReady || g_HwWedged || g_Kgsl == NULL) {
        return TRUE;
    }
    if (g_ActiveRings > 1u &&
        InterlockedCompareExchange(&g_PreemptState, 0, 0) == A650_PREEMPT_NONE &&
        (KgslR32(0x0807u) & KGSL_RING_MASK) != (g_RingWptr[g_CurRing] & KGSL_RING_MASK)) {
        HwFencedWriteDirql(0x0807u, g_RingWptr[g_CurRing], 1u);
        g_RingRestoreWptr[g_CurRing] = FALSE;
    }
    if (HwAnyOtherRingPendingDirql()) {
        HwPreemptTriggerDirql();
    }
    HwArmFenceIrqDirql();
    return TRUE;
}

VOID HwArmFenceIrq(VOID)
{
    if (!g_HwReady || g_HwWedged || g_Kgsl == NULL || KeGetCurrentIrql() > DISPATCH_LEVEL) {
        return;
    }
    if (g_DxgkSyncValid && g_DxgkSync.DxgkCbSynchronizeExecution != NULL) {
        BOOLEAN syncRet = FALSE;
        NTSTATUS st = g_DxgkSync.DxgkCbSynchronizeExecution(
            g_DxgkSync.DeviceHandle, HwArmFenceIrqSyncCb, NULL, 0u, &syncRet);
        if (!NT_SUCCESS(st) && KeGetCurrentIrql() == PASSIVE_LEVEL) {
            (void)HwArmFenceIrqSyncCb(NULL);
        }
    } else if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        (void)HwArmFenceIrqSyncCb(NULL);
    }
}

/* DIRQL-safe fenced register write (exact mainline a6xx_fenced_write) */
static VOID HwFencedWriteDirql(ULONG RegDw, ULONG Val, ULONG Mask)
{
    KgslW32(RegDw, Val);
    DmbSy();
    if (g_Gmu == NULL || !g_IfpcEnabled) return;
    for (ULONG i = 0; i < 64u; i++) {
        if ((GmuDwR32(0x23B13u) & Mask) == 0u) return;
        KeStallExecutionProcessor(5u);
        KgslW32(RegDw, Val);
        DmbSy();
    }
}

static VOID HwPreemptKeepaliveDirql(BOOLEAN On)
{
    if (g_Gmu != NULL && g_IfpcEnabled) {
        GmuDwW32(REG_A6XX_GMU_PWR_COL_PREEMPT_KEEPALIVE, On ? 1u : 0u);
        DmbSy();
        if (On) {
            for (ULONG t = 0; t < 200u; t++) {
                if (GmuDwR32(0x23B10u) == 0u) {
                    break;
                }
                KeStallExecutionProcessor(1u);
            }
        }
    }
}

/* Exact mainline a6xx_preempt.h: get_next_ring() (DIRQL-safe) */
static ULONG HwPickNextRingDirql(VOID)
{
    if (g_ActiveRings <= 1u || g_MemptrsVa == NULL) return 0u;
    for (ULONG r = 0; r < g_ActiveRings; r++) {
        ULONG rptr = (r == g_CurRing)
                     ? (KgslR32(0x0806u) & KGSL_RING_MASK)
                     : (g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_RPTR] & KGSL_RING_MASK);
        BOOLEAN empty = (g_RingWptr[r] == rptr);
        if (!empty && r == g_CurRing) {
            ULONG done = g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BR];
            empty = ((LONG)(done - g_RingSubmittedFence[r]) >= 0);
        }
        if (!empty) {
            return r;
        }
    }
    return g_CurRing;
}

static VOID HwPreemptIrqDirql(VOID);

/* Check if A650 SQE already completed the switch to g_NextRing (RB_BASE==next & rptr advanced
 * or idle >= 2 ms) while leaving CP_CONTEXT_SWITCH_CNTL.STOP latched at 1 with zero error.
 * If so, clear STOP=0 so software can immediately complete the transition and flush WPTR. */
static BOOLEAN HwPreemptTryClearStuckStopDirql(ULONG Cntl, ULONG RecErr)
{
    ULONG next = g_NextRing;
    if (next >= A650_NR_RINGS || g_PreemptRecVa[next] == NULL) {
        return FALSE;
    }
    ULONGLONG hwRbBase   = ((ULONGLONG)KgslR32(0x0801u) << 32) | KgslR32(0x0800u);
    ULONGLONG nextRbBase = g_KernVaBase + A650_OFF_RING + (ULONGLONG)next * A650_RING_STRIDE_BYTES;
    ULONG hwRptr = KgslR32(0x0806u) & KGSL_RING_MASK;
    ULONG hwWptr = KgslR32(0x0807u) & KGSL_RING_MASK;
    ULONG rbbmSt = KgslR32(0x0210u);
    LARGE_INTEGER freq = { 0 };
    LONGLONG now = KeQueryPerformanceCounter(&freq).QuadPart;
    LONGLONG t0  = InterlockedCompareExchange64(&g_PreemptTriggerQpc, 0, 0);
    ULONGLONG elapsedMs = (freq.QuadPart > 0 && now > t0 && t0 > 0)
                          ? (((ULONGLONG)(now - t0) * 1000ULL) / (ULONGLONG)freq.QuadPart)
                          : 0ULL;
    if (A650PreemptIsHwAlreadyOnNextRing(hwRbBase, nextRbBase, Cntl, RecErr,
                                         hwRptr, hwWptr, g_PreemptRecVa[next]->rptr,
                                         rbbmSt, elapsedMs, KGSL_RING_MASK)) {
        HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, 0u, 2u);
        InterlockedIncrement(&g_PreemptStopFixups);
        return TRUE;
    }
    return FALSE;
}

/* Reconcile completed HW preemption switch if CP_SW IRQ was raced/delayed,
 * and recover if CP_CONTEXT_SWITCH_CNTL.STOP=1 deadlocked on an already-idle (rptr==wptr) ring. */
static VOID HwPreemptReconcileDirql(VOID)
{
    if (g_ActiveRings > 1u &&
        InterlockedCompareExchange(&g_PreemptState, 0, 0) == A650_PREEMPT_TRIGGERED) {
        ULONG cntl = KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL);
        if ((cntl & A7XX_CP_CTX_SW_CNTL_STOP) == 0u) {
            /* Match mainline a6xx_preempt.c: never clear RBBM_INT_CP_SW (0x0037) outside
             * HwIsr while CP_SW is unmasked, or we de-assert level-triggered SPI 300 behind
             * GIC-600's back and race into spurious status==0 ISRs. If CP_SW is already
             * in-flight, HwIsr clears it and HwPreemptIrqDirql() safely ignores it once
             * g_PreemptState transitions out of TRIGGERED. */
            HwPreemptIrqDirql();
            return;
        }
        ULONG recErr = 0u;
        if (g_CurRing < A650_NR_RINGS && g_PreemptRecVa[g_CurRing] != NULL) {
            recErr |= g_PreemptRecVa[g_CurRing]->err_no;
        }
        if (g_NextRing < A650_NR_RINGS && g_PreemptRecVa[g_NextRing] != NULL) {
            recErr |= g_PreemptRecVa[g_NextRing]->err_no;
        }
        if (HwPreemptTryClearStuckStopDirql(cntl, recErr)) {
            HwPreemptIrqDirql();
            return;
        }
        /* Detect idle-ring or missed-edge preemption stall on g_CurRing:
         * On A650 SQE, CP_CONTEXT_SWITCH_CNTL.STOP is 0->1 edge-sensitive. If CP already passed
         * CP_CONTEXT_SWITCH_YIELD and parked at rptr==wptr (idle) before STOP=1 latched, or missed
         * the edge while busy, re-arm STOP with a fresh 0->1 pulse before flushing RB_WPTR. */
        if (g_CurRing < A650_NR_RINGS) {
            ULONGLONG hwRbBase  = ((ULONGLONG)KgslR32(0x0801u) << 32) | KgslR32(0x0800u);
            ULONGLONG curRbBase = g_KernVaBase + A650_OFF_RING + (ULONGLONG)g_CurRing * A650_RING_STRIDE_BYTES;
            if (hwRbBase == curRbBase) {
                ULONG hwRptr = KgslR32(0x0806u) & KGSL_RING_MASK;
                ULONG hwWptr = KgslR32(0x0807u) & KGSL_RING_MASK;
                ULONG rbbmSt = KgslR32(0x0210u);
                LARGE_INTEGER freq = { 0 };
                LONGLONG now = KeQueryPerformanceCounter(&freq).QuadPart;
                LONGLONG t0  = InterlockedCompareExchange64(&g_PreemptTriggerQpc, 0, 0);
                ULONGLONG elapsedMs = (freq.QuadPart > 0 && now > t0 && t0 > 0)
                                      ? (((ULONGLONG)(now - t0) * 1000ULL) / (ULONGLONG)freq.QuadPart)
                                      : 0ULL;
                if (hwRptr == hwWptr && (rbbmSt & ~1u) == 0u) {
                    if (elapsedMs >= 2ULL && g_RingWptr[g_CurRing] != hwWptr) {
                        /* Re-arm STOP with a fresh 0->1 edge; only flush WPTR if SQE did not
                         * immediately complete the switch to g_NextRing on the 0->1 pulse! */
                        HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, 0u, 2u);
                        HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_CNTL,
                                           A7XX_CP_CTX_SW_CNTL_LEVEL_RING | A7XX_CP_CTX_SW_CNTL_STOP, 2u);
                        ULONGLONG rbAfter = ((ULONGLONG)KgslR32(0x0801u) << 32) | KgslR32(0x0800u);
                        ULONG cntlAfter   = KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL);
                        if (rbAfter != curRbBase || (cntlAfter & A7XX_CP_CTX_SW_CNTL_STOP) == 0u) {
                            if ((cntlAfter & A7XX_CP_CTX_SW_CNTL_STOP) == 0u) {
                                HwPreemptIrqDirql();
                            }
                            return;
                        }
                        HwFencedWriteDirql(0x0807u, g_RingWptr[g_CurRing], 1u);
                        g_RingRestoreWptr[g_CurRing] = FALSE;
                        InterlockedExchange64(&g_PreemptTriggerQpc, now);
                    }
                } else if (elapsedMs >= 4ULL && g_RingVa[g_CurRing] != NULL) {
                    ULONG bvRptr = KgslR32(0x0A66u) & KGSL_RING_MASK;
                    if (!A650PreemptIsBvYieldHazard((const uint32_t *)g_RingVa[g_CurRing],
                                                    hwRptr, bvRptr, hwWptr, KGSL_RING_MASK)) {
                        HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, 0u, 2u);
                        HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_CNTL,
                                           A7XX_CP_CTX_SW_CNTL_LEVEL_RING | A7XX_CP_CTX_SW_CNTL_STOP, 2u);
                        InterlockedExchange64(&g_PreemptTriggerQpc, now);
                    }
                }
            }
        }
    }
}

typedef struct _A650_KICK_YIELD_CTX {
    ULONG Ring;
    ULONG NewWptr;
} A650_KICK_YIELD_CTX;

static BOOLEAN HwKickYieldSyncCb(PVOID Context)
{
    const A650_KICK_YIELD_CTX *kc = (const A650_KICK_YIELD_CTX *)Context;
    if (!g_HwReady || g_HwWedged || g_CurRing != kc->Ring) {
        return TRUE;
    }
    if (InterlockedCompareExchange(&g_PreemptState, 0, 0) != A650_PREEMPT_TRIGGERED) {
        return TRUE;
    }
    ULONGLONG hwRbBase  = ((ULONGLONG)KgslR32(0x0801u) << 32) | KgslR32(0x0800u);
    ULONGLONG curRbBase = g_KernVaBase + A650_OFF_RING + (ULONGLONG)kc->Ring * A650_RING_STRIDE_BYTES;
    if (hwRbBase != curRbBase) {
        /* Hardware already switched RB_BASE to g_NextRing; reconcile instead of touching WPTR */
        HwPreemptReconcileDirql();
        return TRUE;
    }
    /* Re-arm STOP with a fresh 0->1 edge first. If SQE immediately accepts the pulse and
     * switches away from kc->Ring, do NOT touch the new ring's CP_RB_WPTR! */
    HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, 0u, 2u);
    HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_CNTL,
                       A7XX_CP_CTX_SW_CNTL_LEVEL_RING | A7XX_CP_CTX_SW_CNTL_STOP, 2u);
    ULONGLONG rbAfter = ((ULONGLONG)KgslR32(0x0801u) << 32) | KgslR32(0x0800u);
    ULONG cntlAfter   = KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL);
    if (rbAfter != curRbBase || (cntlAfter & A7XX_CP_CTX_SW_CNTL_STOP) == 0u) {
        if ((cntlAfter & A7XX_CP_CTX_SW_CNTL_STOP) == 0u) {
            HwPreemptIrqDirql();
        }
        return TRUE;
    }
    g_RingWptr[kc->Ring] = kc->NewWptr;
    DmbSy();
    HwFencedWriteDirql(0x0807u, kc->NewWptr, 1u);
    g_RingRestoreWptr[kc->Ring] = FALSE;
    InterlockedExchange64(&g_PreemptTriggerQpc, KeQueryPerformanceCounter(NULL).QuadPart);
    return TRUE;
}

/* PASSIVE_LEVEL helper called from HwWaitFenceEx: if CP_CONTEXT_SWITCH_CNTL.STOP=1 has stalled
 * >= 2 ms on an already-idle ring (hwRptr == hwWptr, RBBM_STATUS == 0x1), acquire g_HwLock
 * without blocking submitters, re-arm STOP (0->1) and either flush any queued submit on g_CurRing
 * (when g_RingRestoreWptr[r] is set) or append a bare SYNC|BOTH + IB1LIST_END + YIELD packet so
 * SQE wakes up and completes the preemption switch in < 50 us. */
static VOID HwKickStuckIdlePreempt(VOID)
{
    if (g_ActiveRings <= 1u || !g_HwReady || g_HwWedged || g_Kgsl == NULL ||
        KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    if (InterlockedCompareExchange(&g_PreemptState, 0, 0) != A650_PREEMPT_TRIGGERED) {
        return;
    }
    LARGE_INTEGER freq = { 0 };
    LONGLONG now = KeQueryPerformanceCounter(&freq).QuadPart;
    LONGLONG t0  = InterlockedCompareExchange64(&g_PreemptTriggerQpc, 0, 0);
    if (freq.QuadPart <= 0 || t0 <= 0 || now <= t0) {
        return;
    }
    ULONGLONG elapsedMs = ((ULONGLONG)(now - t0) * 1000ULL) / (ULONGLONG)freq.QuadPart;
    if (elapsedMs < 2ULL) {
        return;
    }
    LARGE_INTEGER zeroTo;
    zeroTo.QuadPart = 0LL;
    if (KeWaitForSingleObject(&g_HwLock, Executive, KernelMode, FALSE, &zeroTo) != STATUS_SUCCESS) {
        return;
    }
    ULONG r = g_CurRing;
    BOOLEAN needReconcile = FALSE;
    if (r < A650_NR_RINGS && g_RingVa[r] != NULL &&
        InterlockedCompareExchange(&g_PreemptState, 0, 0) == A650_PREEMPT_TRIGGERED) {
        ULONGLONG hwRbBase  = ((ULONGLONG)KgslR32(0x0801u) << 32) | KgslR32(0x0800u);
        ULONGLONG curRbBase = g_KernVaBase + A650_OFF_RING + (ULONGLONG)r * A650_RING_STRIDE_BYTES;
        ULONG cntl   = KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL);
        ULONG hwRptr = KgslR32(0x0806u) & KGSL_RING_MASK;
        ULONG hwWptr = KgslR32(0x0807u) & KGSL_RING_MASK;
        ULONG rbbmSt = KgslR32(0x0210u);
        if (hwRbBase != curRbBase) {
            needReconcile = TRUE;
        } else if ((cntl & A7XX_CP_CTX_SW_CNTL_STOP) != 0u &&
                   hwRptr == hwWptr && (rbbmSt & ~1u) == 0u) {
            A650_KICK_YIELD_CTX kc;
            BOOLEAN doKick = FALSE;
            kc.Ring = r;
            if (g_RingWptr[r] != hwWptr) {
                /* Queued submit already sitting in g_RingVa[r] ending in YIELD: pulse STOP 0->1 + flush */
                kc.NewWptr = g_RingWptr[r];
                doKick = TRUE;
            } else if (((hwRptr - hwWptr - 1u) & KGSL_RING_MASK) >= 16u) {
                volatile ULONG *rva = g_RingVa[r];
                ULONG w = hwWptr;
                rva[(w + 0u) & KGSL_RING_MASK] = Pm4Type7(0x17u, 1u);
                rva[(w + 1u) & KGSL_RING_MASK] = A650_CP_THREAD_SYNC | A650_CP_THREAD_BOTH;
                rva[(w + 2u) & KGSL_RING_MASK] = Pm4Type7(0x65u, 1u);
                rva[(w + 3u) & KGSL_RING_MASK] = 0x0000000Eu; /* IB1LIST end */
                rva[(w + 4u) & KGSL_RING_MASK] = Pm4Type7(A650_CP_CONTEXT_SWITCH_YIELD, 4u);
                rva[(w + 5u) & KGSL_RING_MASK] = 0u;
                rva[(w + 6u) & KGSL_RING_MASK] = 0u;
                rva[(w + 7u) & KGSL_RING_MASK] = 1u;
                rva[(w + 8u) & KGSL_RING_MASK] = 0u;
                DmbSy();
                kc.NewWptr = (w + 9u) & KGSL_RING_MASK;
                doKick = TRUE;
            }
            if (doKick) {
                if (g_DxgkSyncValid && g_DxgkSync.DxgkCbSynchronizeExecution != NULL) {
                    BOOLEAN syncRet = FALSE;
                    (void)g_DxgkSync.DxgkCbSynchronizeExecution(
                        g_DxgkSync.DeviceHandle, HwKickYieldSyncCb, &kc, 0u, &syncRet);
                } else {
                    (void)HwKickYieldSyncCb(&kc);
                }
            }
        }
    }
    KeReleaseMutex(&g_HwLock, FALSE);
    if (needReconcile) {
        HwTriggerPreempt(0u);
    }
}

/* Exact mainline a6xx_preempt.c: a6xx_preempt_trigger() (called at DIRQL or under SynchronizeExecution) */
static VOID HwPreemptTriggerDirql(VOID)
{
    ULONG next;
    ULONG cntl;
    ULONGLONG smmuIova, recIova;
    A650_CP_SMMU_INFO *sinfo;
    A650_PREEMPT_RECORD *rec;

    if (g_ActiveRings <= 1u || !g_HwReady || g_HwWedged ||
        g_PreemptSmmuVa == NULL || g_MemptrsVa == NULL) {
        return;
    }
    HwPreemptReconcileDirql();
    if (InterlockedCompareExchange(&g_PreemptState, A650_PREEMPT_START, A650_PREEMPT_NONE) != A650_PREEMPT_NONE) {
        return; /* Preemption already in flight */
    }

    next = HwPickNextRingDirql();
    if (next == g_CurRing) {
        if (g_RingRestoreWptr[g_CurRing] ||
            (KgslR32(0x0807u) & KGSL_RING_MASK) != (g_RingWptr[g_CurRing] & KGSL_RING_MASK)) {
            HwFencedWriteDirql(0x0807u, g_RingWptr[g_CurRing], 1u);
            g_RingRestoreWptr[g_CurRing] = FALSE;
        }
        InterlockedExchange(&g_PreemptState, A650_PREEMPT_NONE);
        return;
    }

    /* Prevent 0-dword back-to-back A->B->A preemption before freshly restored g_CurRing
     * has executed CP_SET_PSEUDO_REG (which arms SQE's NON_SECURE_SAVE_ADDR for g_CurRing).
     * Without this guard, triggering 2->0 immediately after 0->2 (with RING[2] still at 0 dwords)
     * caused SQE to switch RB to RING[0] while leaving CB0_TTBR0 on RING[2] and STOP=1! */
    if (g_CurRingNeedProgress) {
        ULONG curRptr = KgslR32(0x0806u) & KGSL_RING_MASK;
        ULONG curWptr = KgslR32(0x0807u) & KGSL_RING_MASK;
        ULONG curDone = g_MemptrsVa[MEMPTRS_RING(g_CurRing) + MEMPTRS_OFF_FENCE_BR];
        if (!A650PreemptCanSwitchCurRing(1, g_CurRingEntryRptr, g_CurRingEntryDone,
                                         curRptr, curWptr, curDone,
                                         g_CurRingEntryMinDw, KGSL_RING_MASK)) {
            if (g_RingRestoreWptr[g_CurRing] ||
                curWptr != (g_RingWptr[g_CurRing] & KGSL_RING_MASK)) {
                HwFencedWriteDirql(0x0807u, g_RingWptr[g_CurRing], 1u);
                g_RingRestoreWptr[g_CurRing] = FALSE;
            }
            InterlockedExchange(&g_PreemptState, A650_PREEMPT_NONE);
            HwArmFenceIrqDirql();
            return;
        }
        g_CurRingNeedProgress = FALSE;
    }

    /* Prevent A650 BR/BV yield-crossing split (CP_OPCODE_ERROR_BV 0x2000):
     * Never assert CP_CONTEXT_SWITCH_CNTL.STOP=1 while BV has already stepped past a
     * CP_CONTEXT_SWITCH_YIELD ahead of BR, or while BR/BV are straddling a non-terminal
     * YIELD with another submit already queued in CP_RB_WPTR. Spin up to 8 us for the
     * 5-dword YIELD to clear; if still in the hazard zone, defer cleanly and re-arm BIT(20). */
    if (g_CurRing < A650_NR_RINGS && g_RingVa[g_CurRing] != NULL) {
        ULONG brRptr = KgslR32(0x0806u) & KGSL_RING_MASK;
        ULONG bvRptr = KgslR32(0x0A66u) & KGSL_RING_MASK;
        ULONG curWptr = KgslR32(0x0807u) & KGSL_RING_MASK;
        if (A650PreemptIsBvYieldHazard((const uint32_t *)g_RingVa[g_CurRing],
                                       brRptr, bvRptr, curWptr, KGSL_RING_MASK)) {
            BOOLEAN stillHazard = TRUE;
            for (ULONG waitUs = 0u; waitUs < 8u; waitUs++) {
                KeStallExecutionProcessor(1u);
                brRptr = KgslR32(0x0806u) & KGSL_RING_MASK;
                bvRptr = KgslR32(0x0A66u) & KGSL_RING_MASK;
                curWptr = KgslR32(0x0807u) & KGSL_RING_MASK;
                if (!A650PreemptIsBvYieldHazard((const uint32_t *)g_RingVa[g_CurRing],
                                                brRptr, bvRptr, curWptr, KGSL_RING_MASK)) {
                    stillHazard = FALSE;
                    break;
                }
            }
            if (stillHazard) {
                InterlockedIncrement(&g_PreemptBvDeferCount);
                InterlockedExchange(&g_PreemptState, A650_PREEMPT_NONE);
                HwArmFenceIrqDirql();
                return;
            }
        }
    }

    sinfo = (A650_CP_SMMU_INFO *)((PUCHAR)g_PreemptSmmuVa + (SIZE_T)next * PAGE_SIZE);
    rec = g_PreemptRecVa[next];
    if (rec == NULL) {
        InterlockedExchange(&g_PreemptState, A650_PREEMPT_NONE);
        return;
    }
    {
        /* Exact mainline a6xx_preempt.c:236-243: restore GPU-executed memptrs->ttbr0 & context_idr! */
        ULONGLONG ringTtbr0 = ((ULONGLONG)g_MemptrsVa[MEMPTRS_RING(next) + MEMPTRS_OFF_TTBR0_LO + 1u] << 32) |
                              (ULONGLONG)g_MemptrsVa[MEMPTRS_RING(next) + MEMPTRS_OFF_TTBR0_LO];
        ULONG ringCtxIdr    = g_MemptrsVa[MEMPTRS_RING(next) + MEMPTRS_OFF_TTBR0_LO + 2u];
        if (ringTtbr0 == 0ULL) {
            ringTtbr0 = g_RingTtbr0Pa[next] | ((ULONGLONG)g_RingAsid[next] << 48);
        }
        sinfo->ttbr0 = ringTtbr0;
        sinfo->context_idr = ringCtxIdr;
    }
    rec->wptr = g_RingWptr[next];
    g_RingRestoreWptr[next] = FALSE;
    DsbSy();

    HwPreemptKeepaliveDirql(TRUE);

    smmuIova = g_KernVaBase + A650_OFF_PREEMPT_SMMU + (ULONGLONG)next * PAGE_SIZE;
    recIova  = g_KernVaBase + A650_OFF_PREEMPT_REC_BASE + (ULONGLONG)next * A650_PREEMPT_REC_STRIDE;

    HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_LO, (ULONG)smmuIova, 2u);
    HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_HI, (ULONG)(smmuIova >> 32), 2u);
    HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_LO, (ULONG)recIova, 2u);
    HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_HI, (ULONG)(recIova >> 32), 2u);

    g_NextRing = next;
    InterlockedExchange64(&g_PreemptTriggerQpc, KeQueryPerformanceCounter(NULL).QuadPart);
    InterlockedExchange(&g_PreemptState, A650_PREEMPT_TRIGGERED);

    /* Clean ring-level preemption (LEVEL_RING | STOP): switches cleanly at CP_CONTEXT_SWITCH_YIELD
     * boundaries without corrupting mid-bin GMEM/BV state (no NON_PRIV_SAVE_ADDR needed).
     * Never clear unmasked CP_SW (0x0037) outside HwIsr; HwPreemptIrqDirql() cleanly handles
     * any raced CP_SW while STOP==1 && recErr==0 without poisoning g_PreemptState. */
    cntl = A7XX_CP_CTX_SW_CNTL_LEVEL_RING | A7XX_CP_CTX_SW_CNTL_STOP;
    HwFencedWriteDirql(REG_A7XX_CP_CONTEXT_SWITCH_CNTL, cntl, 2u);
}

/* Exact mainline a6xx_preempt.c: a6xx_preempt_irq() (DIRQL on A6XX_RBBM_INT_0_MASK_CP_SW) */
static VOID HwPreemptIrqDirql(VOID)
{
    ULONG st;
    if (InterlockedCompareExchange(&g_PreemptState, A650_PREEMPT_PENDING, A650_PREEMPT_TRIGGERED) != A650_PREEMPT_TRIGGERED) {
        return;
    }
    st = KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL);
    if ((st & A7XX_CP_CTX_SW_CNTL_STOP) != 0u) {
        ULONG recErr = 0u;
        if (g_CurRing < A650_NR_RINGS && g_PreemptRecVa[g_CurRing] != NULL) {
            recErr |= g_PreemptRecVa[g_CurRing]->err_no;
        }
        if (g_NextRing < A650_NR_RINGS && g_PreemptRecVa[g_NextRing] != NULL) {
            recErr |= g_PreemptRecVa[g_NextRing]->err_no;
        }
        if ((st & 0x2u) == 0u && recErr == 0u) {
            if (!HwPreemptTryClearStuckStopDirql(st, recErr)) {
                /* Spurious/raced CP_SW while hardware is still cleanly switching with zero error:
                 * restore TRIGGERED so the genuine completion CP_SW finishes the switch without
                 * poisoning g_PreemptState to FAULTED. */
                InterlockedExchange(&g_PreemptState, A650_PREEMPT_TRIGGERED);
                return;
            }
            /* Hardware already switched RB_BASE to g_NextRing and ran past rec[next]->rptr:
             * STOP has been cleared above, fall through to complete transition cleanly! */
        } else {
            InterlockedExchange(&g_PreemptState, A650_PREEMPT_FAULTED);
            InterlockedIncrement(&g_PreemptFaults);
            g_PendingErrStatus |= A650_RBBM_INT_CP_SW;
            HwPreemptKeepaliveDirql(FALSE);
            return;
        }
    }

    g_CurRing = g_NextRing;
    InterlockedIncrement(&g_PreemptCount);
    {
        ULONG entryRptr = (g_CurRing < A650_NR_RINGS && g_PreemptRecVa[g_CurRing] != NULL)
                          ? (g_PreemptRecVa[g_CurRing]->rptr & KGSL_RING_MASK)
                          : (KgslR32(0x0806u) & KGSL_RING_MASK);
        ULONG entryMinDw = A650_PREEMPT_MIN_DW_SMMU;
        if (g_CurRing < A650_NR_RINGS && g_RingVa[g_CurRing] != NULL &&
            g_RingVa[g_CurRing][(entryRptr + 2u) & KGSL_RING_MASK] == Pm4Type7(A650_CP_SET_PSEUDO_REG, 12u)) {
            entryMinDw = A650_PREEMPT_MIN_DW_PLAIN;
        }
        g_CurRingEntryRptr = entryRptr;
        g_CurRingEntryDone = (g_MemptrsVa != NULL && g_CurRing < A650_NR_RINGS)
                             ? g_MemptrsVa[MEMPTRS_RING(g_CurRing) + MEMPTRS_OFF_FENCE_BR] : 0u;
        g_CurRingEntryMinDw = entryMinDw;
        g_CurRingNeedProgress = TRUE;
    }
    if (g_RingRestoreWptr[g_CurRing] ||
        (KgslR32(0x0807u) & KGSL_RING_MASK) != (g_RingWptr[g_CurRing] & KGSL_RING_MASK)) {
        HwFencedWriteDirql(0x0807u, g_RingWptr[g_CurRing], 1u);
        g_RingRestoreWptr[g_CurRing] = FALSE;
    }
    InterlockedExchange(&g_PreemptState, A650_PREEMPT_NONE);
    HwPreemptKeepaliveDirql(FALSE);

    /* Retrigger if an even higher-priority ring became runnable while switch was in flight
     * (g_CurRingNeedProgress ensures freshly restored g_CurRing runs past CP_SET_PSEUDO_REG first). */
    HwPreemptTriggerDirql();
}

/* Fast zero-MMIO check: does any ring other than g_CurRing have pending work, or is a preempt active? */
static BOOLEAN HwAnyOtherRingPendingDirql(VOID)
{
    volatile ULONG *memptrs = g_MemptrsVa;
    ULONG activeRings = g_ActiveRings;
    if (activeRings > A650_NR_RINGS) {
        activeRings = A650_NR_RINGS;
    }
    if (!g_HwReady || activeRings <= 1u || memptrs == NULL) {
        return FALSE;
    }
    if (InterlockedCompareExchange(&g_PreemptState, 0, 0) != A650_PREEMPT_NONE) {
        return TRUE;
    }
    if (g_RingRestoreWptr[g_CurRing]) {
        return TRUE;
    }
    for (ULONG r = 0u; r < activeRings; r++) {
        if (r == g_CurRing) {
            continue;
        }
        ULONG rptr = memptrs[MEMPTRS_RING(r) + MEMPTRS_OFF_RPTR] & KGSL_RING_MASK;
        if (g_RingWptr[r] != rptr) {
            return TRUE;
        }
    }
    return FALSE;
}

BOOLEAN HwIsr(PBOOLEAN QueueDpc)
{
    ULONG status, mask;

    if (QueueDpc != NULL) {
        *QueueDpc = FALSE;
    }
    if (!g_HwReady || g_Kgsl == NULL || g_Gmu == NULL) {
        return FALSE;
    }
    InterlockedIncrement(&g_IsrEntries);

    if (g_IfpcEnabled) {
        if (++g_KeepaliveRef == 1) {
            GmuDwW32(0x1F8C3u, 1u);
            DmbSy();
        }
        for (ULONG t = 0; t < 200u; t++) {
            if (GmuDwR32(0x23B10u) == 0u) {
                break;
            }
            KeStallExecutionProcessor(1u);
        }
    }

    /* On-demand one-shot fence IRQ handler:
     * When BIT(20) CP_CACHE_FLUSH_TS fires, IMMEDIATELY mask BIT(20) back to BASE_MASK
     * BEFORE clearing RBBM_INT_CLEAR_CMD and returning to GICv3 EOI. This guarantees
     * SPI 300 is strictly LOW at EOI (eliminating back-to-back level-high interrupt storms
     * that trip Windows ARM64 HAL GICD_ICENABLER storm protection), while HwDpc wakes all
     * sleeping waiters so any still-pending waiter cleanly re-arms BIT(20) at PASSIVE_LEVEL. */
    mask = KgslR32(0x0038u);
    status = KgslR32(0x0201u); /* REG_A6XX_RBBM_INT_0_STATUS */
    if (status != 0u && status != 0xFFFFFFFFu) {
        BOOLEAN sawFence = FALSE;
        for (ULONG pass = 0u; pass < 8u && status != 0u && status != 0xFFFFFFFFu; pass++) {
            if (status & A650_RBBM_INT_FENCE_BITS) {
                sawFence = TRUE;
                /* One-shot disarm BIT(20) BEFORE clearing 0x0037 so a follow-up submit cannot
                 * re-assert SPI 300 while we are clearing/EOI-ing! */
                mask &= ~A650_RBBM_INT_FENCE_BITS;
                KgslW32(0x0038u, mask);
                InterlockedExchange(&g_FenceIrqArmed, 0);
            }
            KgslW32(0x0037u, status); /* REG_A6XX_RBBM_INT_CLEAR_CMD */
            DsbSy();

            if (pass == 0u) {
                InterlockedIncrement(&g_IrqCount);
            }
            if (status & A650_RBBM_INT_ERROR_BITS) {
                g_LastRbbmFault = status;
                g_PendingErrStatus |= (status & A650_RBBM_INT_ERROR_BITS);
                InterlockedIncrement(&g_ErrIrqCount);
                if (QueueDpc != NULL) *QueueDpc = TRUE;
            }
            if (status & A650_RBBM_INT_CP_SW) {
                HwPreemptIrqDirql();
            }
            if (status & A650_RBBM_INT_FENCE_BITS) {
                InterlockedIncrement(&g_FenceIrqCount);
                if (HwAnyOtherRingPendingDirql()) {
                    HwPreemptTriggerDirql();
                }
            }
            /* Re-read AFTER preemption work to ensure all enabled bits are LOW before GIC EOI */
            status = KgslR32(0x0201u);
            if ((status & mask) == 0u) {
                break;
            }
        }
        /* Mask noisy sticky error bits while keeping CP_SW active */
        if (status != 0xFFFFFFFFu &&
            ((status & mask) & ~(A650_RBBM_INT_FENCE_BITS | A650_RBBM_INT_CP_SW)) != 0u) {
            mask &= (A650_RBBM_INT_FENCE_BITS | A650_RBBM_INT_CP_SW);
            KgslW32(0x0038u, mask);
            KgslW32(0x0037u, status);
            DsbSy();
            (void)KgslR32(0x0201u);
        }
        DmbSy();
        if (QueueDpc != NULL && (sawFence || InterlockedCompareExchange(&g_FenceWaiters, 0, 0) > 0)) {
            *QueueDpc = TRUE;
        }
    }

    if (g_IfpcEnabled && g_KeepaliveRef > 0 && --g_KeepaliveRef == 0) {
        GmuDwW32(0x1F8C3u, 0u);
        DsbSy();
    }
    /* Match mainline Linux a6xx_irq() (always returns IRQ_HANDLED): GSIV 0x14C (GIC_SPI 300)
     * is Exclusive to Adreno 650 RBBM; returning FALSE on a raced/spurious status==0 wake
     * causes Windows ARM64 HAL to permanently disable SPI 300 in GICD_ICENABLER! */
    return TRUE;
}

static ULONG HwCompletedFenceWithMemptrs(volatile ULONG *memptrs, ULONG activeRings)
{
    if (activeRings <= 1u) {
        return memptrs[MEMPTRS_RING(0u) + MEMPTRS_OFF_FENCE_BR];
    }
    /* Return conservative global watermark: min completed across busy rings, or max across all if idle */
    BOOLEAN anyBusy = FALSE;
    ULONG minBusy = 0u;
    ULONG maxDone = memptrs[MEMPTRS_RING(0u) + MEMPTRS_OFF_FENCE_BR];
    for (ULONG r = 0; r < activeRings; r++) {
        ULONG done = memptrs[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BR];
        ULONG sub  = g_RingSubmittedFence[r];
        if ((LONG)(done - maxDone) > 0) maxDone = done;
        if ((LONG)(sub - done) > 0) {
            if (!anyBusy || (LONG)(done - minBusy) < 0) {
                minBusy = done;
                anyBusy = TRUE;
            }
        }
    }
    return anyBusy ? minBusy : maxDone;
}

static BOOLEAN HwIsFenceDone(ULONG Fence)
{
    BOOLEAN done = FALSE;
    if (Fence == 0u) return TRUE;
    if (!g_HwReady || !HwAcquireMemRef()) return FALSE;
    volatile ULONG *memptrs = g_MemptrsVa;
    ULONG activeRings = g_ActiveRings;
    if (activeRings > A650_NR_RINGS) activeRings = A650_NR_RINGS;
    if (g_HwReady && memptrs != NULL) {
        DmbSy();
        if (activeRings <= 1u) {
            done = ((LONG)(memptrs[MEMPTRS_RING(0u) + MEMPTRS_OFF_FENCE_BR] - Fence) >= 0);
        } else {
            /* Fall back to the global completion floor on table wrap. */
            ULONG idx = Fence & A650_FENCE_RING_MASK;
            ULONGLONG slot = (ULONGLONG)InterlockedCompareExchange64(&g_FenceRingTab[idx], 0, 0);
            ULONG tagFence = (ULONG)(slot >> 32);
            ULONG r = (ULONG)slot;
            if (tagFence == Fence && r < activeRings) {
                done = ((LONG)(memptrs[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BR] - Fence) >= 0);
            } else {
                done = ((LONG)(HwCompletedFenceWithMemptrs(memptrs, activeRings) - Fence) >= 0);
            }
        }
    }
    HwReleaseMemRef();
    return done;
}

#if ELISH_PORT
static BOOLEAN HwArmFencePollLocked(VOID)
{
    if (!g_FencePollTimer || !g_HwReady || g_HwLowPower || g_ActiveRings != 1u)
        return FALSE;
    if (!g_FencePollArmed) {
        g_FencePollArmed = TRUE;
        (void)ExSetTimer(g_FencePollTimer, -2500LL, 0, NULL);
    }
    return TRUE;
}

static VOID HwFencePoll(PEX_TIMER Timer, PVOID Context)
{
    KLOCK_QUEUE_HANDLE lq;
    BOOLEAN pending = FALSE;
    UNREFERENCED_PARAMETER(Context);
    KeAcquireInStackQueuedSpinLock(&g_FenceWaiterLock, &lq);
    if (Timer == g_FencePollTimer) {
        g_FencePollArmed = FALSE;
        if (g_HwReady && !g_HwLowPower) {
            for (PLIST_ENTRY e = g_FenceWaiterList.Flink; e != &g_FenceWaiterList; e = e->Flink) {
                A650_FENCE_WAITER *w = CONTAINING_RECORD(e, A650_FENCE_WAITER, Link);
                if (HwIsFenceDone(w->TargetFence)) {
                    if (!KeSetEvent(&w->Event, IO_VIDEO_INCREMENT, FALSE)) ++g_PollSignals;
                } else {
                    pending = TRUE;
                }
            }
            if (pending) (void)HwArmFencePollLocked();
        }
    }
    KeReleaseInStackQueuedSpinLock(&lq);
}
#endif

static VOID HwWakeFenceWaiters(BOOLEAN WakeAll)
{
    KLOCK_QUEUE_HANDLE lq;
    BOOLEAN hasPending = FALSE;
    BOOLEAN needArm = FALSE;

    if (!g_FenceEventInit) {
        return;
    }
    KeAcquireInStackQueuedSpinLock(&g_FenceWaiterLock, &lq);
    for (PLIST_ENTRY e = g_FenceWaiterList.Flink; e != &g_FenceWaiterList; e = e->Flink) {
        A650_FENCE_WAITER *w = CONTAINING_RECORD(e, A650_FENCE_WAITER, Link);
        if (WakeAll || HwIsFenceDone(w->TargetFence)) {
            KeSetEvent(&w->Event, IO_VIDEO_INCREMENT, FALSE);
        } else {
            hasPending = TRUE;
        }
    }
    KeReleaseInStackQueuedSpinLock(&lq);

    needArm = hasPending;
    if (!WakeAll && !needArm && g_HwReady && HwAcquireMemRef()) {
        if (g_HwReady && g_ActiveRings > 1u && HwAnyOtherRingPendingDirql()) {
            needArm = TRUE;
        }
        HwReleaseMemRef();
    }

    if (!WakeAll && g_HwReady && needArm) {
        HwArmFenceIrq();
        /* Close the narrow window where a waiter's fence retired right before HwArmFenceIrq()
         * cleared stale BIT(20): re-scan satisfied waiters once after arming BIT(20). */
        if (hasPending) {
            KeAcquireInStackQueuedSpinLock(&g_FenceWaiterLock, &lq);
            for (PLIST_ENTRY e = g_FenceWaiterList.Flink; e != &g_FenceWaiterList; e = e->Flink) {
                A650_FENCE_WAITER *w = CONTAINING_RECORD(e, A650_FENCE_WAITER, Link);
                if (HwIsFenceDone(w->TargetFence)) {
                    KeSetEvent(&w->Event, IO_VIDEO_INCREMENT, FALSE);
                }
            }
            KeReleaseInStackQueuedSpinLock(&lq);
        }
    }
}

VOID HwDpc(VOID)
{
    /* Wake ONLY satisfied waiters (eliminating thundering-herd WakeAll storms); if unsatisfied
     * waiters or another pending ring remain, HwWakeFenceWaiters re-arms BIT(20) once cleanly. */
    HwWakeFenceWaiters(FALSE);
    MsmNotifyConsumerProgress();
    HwAccountBusyCycles();
}

ULONG HwIrqCount(VOID)
{
    return (ULONG)InterlockedCompareExchange(&g_IrqCount, 0, 0);
}

/* Mainline Linux a6xx_gpu_busy() equivalent: GMU_CX_GMU_POWER_COUNTER_XOCLK_0 (19.2 MHz) */
ULONGLONG HwReadGpuBusyCycles(VOID)
{
    ULONGLONG cycles = 0ULL;
    if (g_HwReady && HwAcquireMemRef()) {
        volatile UCHAR *gmu = g_Gmu;
        if (g_HwReady && gmu != NULL) {
            ULONG hi0, lo, hi1;
            do {
                hi0 = GmuDwR32Base(gmu, 0x1F845u);
                lo  = GmuDwR32Base(gmu, 0x1F844u);
                hi1 = GmuDwR32Base(gmu, 0x1F845u);
            } while (hi0 != hi1);
            cycles = ((ULONGLONG)hi0 << 32) | lo;
        }
        HwReleaseMemRef();
    }
    return cycles;
}

static A650_PID_BUSY *HwFindOrAllocPidSlotLocked(ULONG Pid, LONGLONG NowQpc)
{
    A650_PID_BUSY *freeSlot = NULL;
    A650_PID_BUSY *lruSlot = &g_PidBusy[0];
    LONGLONG lruTs = 0x7FFFFFFFFFFFFFFFLL;

    if (Pid == 0u) return NULL;
    for (ULONG i = 0u; i < A650_PID_BUSY_SLOTS; i++) {
        if (g_PidBusy[i].Pid == Pid) {
            return &g_PidBusy[i];
        }
        if (g_PidBusy[i].Pid == 0u && freeSlot == NULL) {
            freeSlot = &g_PidBusy[i];
        }
        LONGLONG ts = (g_PidBusy[i].LastSubmitQpc > g_PidBusy[i].LastDrainQpc)
            ? g_PidBusy[i].LastSubmitQpc : g_PidBusy[i].LastDrainQpc;
        if (ts < lruTs) {
            lruTs = ts;
            lruSlot = &g_PidBusy[i];
        }
    }
    A650_PID_BUSY *s = (freeSlot != NULL) ? freeSlot : lruSlot;
    RtlZeroMemory(s, sizeof(*s));
    s->Pid = Pid;
    s->FirstSubmitQpc = NowQpc;
    s->LastSubmitQpc = NowQpc;
    return s;
}

static VOID HwAddPidBusyLocked(ULONG Pid, LONG AddUs, LONGLONG NowQpc)
{
    if (Pid == 0u || AddUs <= 0) return;
    A650_PID_BUSY *s = HwFindOrAllocPidSlotLocked(Pid, NowQpc);
    if (s == NULL) return;
    LONG v = s->PendingBusyUs + AddUs;
    if (v > A650_PID_MAX_DEBT_US) v = A650_PID_MAX_DEBT_US;
    s->PendingBusyUs = v;
}

/* Single-consumer hardware GMU busy-cycle attribution (exact total, per-PID fence split). */
static VOID HwAccountBusyCyclesLocked(LONGLONG NowQpc, LONGLONG Freq)
{
    ULONGLONG curBusy = HwReadGpuBusyCycles();
    ULONGLONG dUs = 0ULL;

    if (curBusy == 0ULL) return;
    if (g_AcctLastBusy == 0ULL || curBusy < g_AcctLastBusy) {
        g_AcctLastBusy = curBusy;
        g_AcctLastQpc = NowQpc;
        return;
    }
    if (curBusy > g_AcctLastBusy) {
        ULONGLONG dBusy = curBusy - g_AcctLastBusy;
        dUs = (dBusy * 1000ULL) / 19200ULL;
        if (Freq > 0 && g_AcctLastQpc > 0 && NowQpc > g_AcctLastQpc) {
            ULONGLONG elapsedUs = ((ULONGLONG)(NowQpc - g_AcctLastQpc) * 1000000ULL) / (ULONGLONG)Freq;
            if (dUs > elapsedUs) dUs = elapsedUs;
        }
        if (dUs > 50000ULL) dUs = 50000ULL;
        g_AcctLastBusy = curBusy;
        g_AcctLastQpc = NowQpc;
    }

    ULONG donePids[16];
    ULONGLONG doneWeights[16];
    ULONG doneCount = 0u;
    ULONGLONG doneTotalW = 0ULL;

    ULONG livePids[16];
    ULONGLONG liveWeights[16];
    ULONG liveCount = 0u;
    ULONGLONG liveTotalW = 0ULL;

    for (ULONG i = 0u; i < A650_FENCE_ACCT_SLOTS; i++) {
        A650_FENCE_ACCT *e = &g_FenceAcct[i];
        if (!e->Active) continue;
        BOOLEAN isDone = HwIsFenceDone(e->Fence);
        if (isDone) {
            e->Active = FALSE;
            ULONG idx = doneCount;
            for (ULONG j = 0u; j < doneCount; j++) {
                if (donePids[j] == e->Pid) { idx = j; break; }
            }
            if (idx == doneCount && doneCount < 16u) {
                donePids[doneCount] = e->Pid;
                doneWeights[doneCount] = 0ULL;
                doneCount++;
            }
            if (idx < doneCount) {
                doneWeights[idx] += (ULONGLONG)e->Weight;
                doneTotalW += (ULONGLONG)e->Weight;
            }
        } else {
            ULONG idx = liveCount;
            for (ULONG j = 0u; j < liveCount; j++) {
                if (livePids[j] == e->Pid) { idx = j; break; }
            }
            if (idx == liveCount && liveCount < 16u) {
                livePids[liveCount] = e->Pid;
                liveWeights[liveCount] = 0ULL;
                liveCount++;
            }
            if (idx < liveCount) {
                liveWeights[idx] += (ULONGLONG)e->Weight;
                liveTotalW += (ULONGLONG)e->Weight;
            }
        }
    }

    if (dUs == 0ULL) return;

    if (doneCount > 0u && doneTotalW > 0ULL) {
        ULONGLONG distributed = 0ULL;
        for (ULONG j = 0u; j < doneCount; j++) {
            ULONGLONG share = (j + 1u == doneCount)
                ? (dUs - distributed)
                : ((dUs * doneWeights[j]) / doneTotalW);
            distributed += share;
            HwAddPidBusyLocked(donePids[j], (LONG)share, NowQpc);
        }
    } else if (liveCount > 0u && liveTotalW > 0ULL) {
        ULONGLONG distributed = 0ULL;
        for (ULONG j = 0u; j < liveCount; j++) {
            ULONGLONG share = (j + 1u == liveCount)
                ? (dUs - distributed)
                : ((dUs * liveWeights[j]) / liveTotalW);
            distributed += share;
            HwAddPidBusyLocked(livePids[j], (LONG)share, NowQpc);
        }
    } else if (g_AcctLastSubmitPid != 0u) {
        HwAddPidBusyLocked(g_AcctLastSubmitPid, (LONG)dUs, NowQpc);
    }
}

VOID HwAccountBusyCycles(VOID)
{
    KIRQL irql;
    LARGE_INTEGER freq = { 0 }, now;
    if (!g_BusyAcctInit || !g_HwReady) return;
    now = KeQueryPerformanceCounter(&freq);
    KeAcquireSpinLock(&g_BusyAcctLock, &irql);
    HwAccountBusyCyclesLocked(now.QuadPart, freq.QuadPart);
    KeReleaseSpinLock(&g_BusyAcctLock, irql);
}

static VOID HwRecordFenceSubmit(ULONG Fence, ULONG Pid, ULONG TotalDwords)
{
    KIRQL irql;
    LARGE_INTEGER freq = { 0 }, now;
    if (!g_BusyAcctInit || Pid == 0u || Fence == 0u) return;
    now = KeQueryPerformanceCounter(&freq);
    KeAcquireSpinLock(&g_BusyAcctLock, &irql);
    HwAccountBusyCyclesLocked(now.QuadPart, freq.QuadPart);
    A650_FENCE_ACCT *e = &g_FenceAcct[g_FenceAcctIdx++ & (A650_FENCE_ACCT_SLOTS - 1u)];
    e->Fence = Fence;
    e->Pid = Pid;
    e->Weight = (TotalDwords >= 64u) ? (TotalDwords / 64u) : 1u;
    e->Active = TRUE;
    A650_PID_BUSY *s = HwFindOrAllocPidSlotLocked(Pid, now.QuadPart);
    if (s != NULL) {
        s->LastFence = Fence;
        s->LastSubmitQpc = now.QuadPart;
    }
    g_AcctLastSubmitPid = Pid;
    KeReleaseSpinLock(&g_BusyAcctLock, irql);
}

ULONG HwLastSubmittedFenceForPid(ULONG Pid)
{
    KIRQL irql;
    ULONG f = 0u;
    if (!g_BusyAcctInit || Pid == 0u) return HwLastSubmittedFence();
    KeAcquireSpinLock(&g_BusyAcctLock, &irql);
    for (ULONG i = 0u; i < A650_PID_BUSY_SLOTS; i++) {
        if (g_PidBusy[i].Pid == Pid) {
            f = g_PidBusy[i].LastFence;
            break;
        }
    }
    KeReleaseSpinLock(&g_BusyAcctLock, irql);
    return f;
}

ULONG HwTakePidBusyUs(ULONG Pid, BOOLEAN SweepOrphans, ULONG MaxUs)
{
    KIRQL irql;
    LARGE_INTEGER freq = { 0 }, now;
    ULONG take = 0u;
    if (!g_BusyAcctInit || !g_HwReady || MaxUs == 0u) return 0u;
    now = KeQueryPerformanceCounter(&freq);
    KeAcquireSpinLock(&g_BusyAcctLock, &irql);
    HwAccountBusyCyclesLocked(now.QuadPart, freq.QuadPart);
    if (Pid != 0u) {
        A650_PID_BUSY *s = HwFindOrAllocPidSlotLocked(Pid, now.QuadPart);
        if (s != NULL) {
            s->LastDrainQpc = now.QuadPart;
            if (s->PendingBusyUs > 0) {
                ULONG avail = (ULONG)s->PendingBusyUs;
                take = (avail > MaxUs) ? MaxUs : avail;
                s->PendingBusyUs -= (LONG)take;
            }
        }
    }
    /* Sweep orphan busy cycles from non-D3D11 processes (native Vulkan / OpenGL / D3D12)
     * that do not emit their own Node 0 telemetry pings so Task Manager's 3D graph still
     * reflects full hardware GPU utilization. */
    if (take < MaxUs && freq.QuadPart > 0) {
        LONGLONG staleD3dTicks = (freq.QuadPart * 800LL) / 1000LL;
        LONGLONG orphanAgeTicks = (Pid == 0u)
            ? 0LL
            : (SweepOrphans ? ((freq.QuadPart * 100LL) / 1000LL) : ((freq.QuadPart * 250LL) / 1000LL));
        for (ULONG i = 0u; i < A650_PID_BUSY_SLOTS && take < MaxUs; i++) {
            A650_PID_BUSY *o = &g_PidBusy[i];
            if (o->Pid == 0u || o->Pid == Pid || o->PendingBusyUs <= 0) continue;
            BOOLEAN isOrphan = FALSE;
            if (Pid == 0u) {
                isOrphan = TRUE;
            } else if (o->LastDrainQpc == 0LL) {
                /* Process has never emitted a D3D11 telemetry ping after >= 100-250 ms (native Vulkan / OpenGL / D3D12) */
                isOrphan = (BOOLEAN)((now.QuadPart - o->FirstSubmitQpc) >= orphanAgeTicks);
            } else if ((now.QuadPart - o->LastDrainQpc) >= staleD3dTicks) {
                /* Process previously drained, then exited or stopped pinging for >= 800 ms */
                isOrphan = TRUE;
            }
            if (isOrphan) {
                ULONG need = MaxUs - take;
                ULONG avail = (ULONG)o->PendingBusyUs;
                ULONG grab = (avail > need) ? need : avail;
                o->PendingBusyUs -= (LONG)grab;
                take += grab;
            }
        }
    }
    KeReleaseSpinLock(&g_BusyAcctLock, irql);
    return take;
}

VOID HwRefundPidBusyUs(ULONG Pid, ULONG UnspentUs)
{
    KIRQL irql;
    LARGE_INTEGER now;
    if (!g_BusyAcctInit || UnspentUs == 0u) return;
    now = KeQueryPerformanceCounter(NULL);
    KeAcquireSpinLock(&g_BusyAcctLock, &irql);
    ULONG targetPid = (Pid != 0u) ? Pid : g_AcctLastSubmitPid;
    HwAddPidBusyLocked(targetPid, (LONG)UnspentUs, now.QuadPart);
    KeReleaseSpinLock(&g_BusyAcctLock, irql);
}

VOID HwDebitPidBusyUs(ULONG Pid, ULONG OvershootUs)
{
    KIRQL irql;
    LARGE_INTEGER now;
    if (!g_BusyAcctInit || OvershootUs == 0u) return;
    if (OvershootUs > 60000u) OvershootUs = 60000u;
    now = KeQueryPerformanceCounter(NULL);
    KeAcquireSpinLock(&g_BusyAcctLock, &irql);
    ULONG targetPid = (Pid != 0u) ? Pid : g_AcctLastSubmitPid;
    A650_PID_BUSY *s = HwFindOrAllocPidSlotLocked(targetPid, now.QuadPart);
    if (s != NULL) {
        LONG v = s->PendingBusyUs - (LONG)OvershootUs;
        if (v < -30000) v = -30000;
        s->PendingBusyUs = v;
    }
    KeReleaseSpinLock(&g_BusyAcctLock, irql);
}

/* Elish GPU KMD Parameters owns the persisted profile. Only the DCVS thread updates the
 * governor state, so a callback can run at DISPATCH_LEVEL without taking locks. */
static volatile LONG g_GpuThermProfile;
static PCALLBACK_OBJECT g_GpuThermProfileObj;
static PVOID g_GpuThermProfileReg;

static VOID HwLogThermalProfile(ULONG profile)
{
    const A650_GPU_THERMAL_PROFILE *p = A650GpuThermalGetProfile(profile);
    LogPrint("hw: gpu thermal profile=%u (trip0=%dC trip1=%dC hyst=%dC maxCool0=%u)\n",
             (unsigned)profile, p->trip0_mc / 1000, p->trip1_mc / 1000,
             p->hyst_mc / 1000, p->trip0_max_cool);
}

static VOID NTAPI HwThermalProfileCallback(PVOID Context, PVOID Arg1, PVOID Arg2)
{
    ULONG_PTR packed = (ULONG_PTR)Arg1;
    ULONG profile = (ULONG)(packed & 0xffffu);
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Arg2);
    if ((packed >> 16) != 0x5448u || profile > 2u) return;
    if (InterlockedExchange(&g_GpuThermProfile, (LONG)profile) != (LONG)profile) {
        if (g_DcvsStopInit) KeSetEvent(&g_DcvsWakeEvent, IO_NO_INCREMENT, FALSE);
        HwLogThermalProfile(profile);
    }
}

static ULONG HwReadThermalProfile(VOID)
{
    UNICODE_STRING path, name;
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    ULONG length, profile = 0;
    ULONG buffer[4]; /* KEY_VALUE_PARTIAL_INFORMATION + one DWORD */
    PKEY_VALUE_PARTIAL_INFORMATION value = (PKEY_VALUE_PARTIAL_INFORMATION)buffer;
    RtlInitUnicodeString(&path, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\elishgpu\\Parameters");
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&key, KEY_QUERY_VALUE, &oa))) return 0;
    RtlInitUnicodeString(&name, L"ThermalProfile");
    if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation, buffer, sizeof(buffer), &length)) &&
        value->Type == REG_DWORD && value->DataLength == sizeof(profile)) {
        RtlCopyMemory(&profile, value->Data, sizeof(profile));
    }
    ZwClose(key);
    return profile <= 2u ? profile : 0u;
}

static VOID HwStartThermalProfileLocked(VOID)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    PCALLBACK_OBJECT req = NULL;
    if (g_GpuThermProfileObj || KeGetCurrentIrql() != PASSIVE_LEVEL) return;

    /* Seed before subscribing so the fallback cannot overwrite a live update.
     * The synchronous request closes the read-to-subscribe window. */
    ULONG profile = HwReadThermalProfile();
    InterlockedExchange(&g_GpuThermProfile, (LONG)profile);
    HwLogThermalProfile(profile);
    RtlInitUnicodeString(&name, L"\\Callback\\ElishGpuThermalProfile");
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    NTSTATUS st = ExCreateCallback(&g_GpuThermProfileObj, &oa, TRUE, TRUE);
    if (!NT_SUCCESS(st)) {
        LogPrint("hw: thermal callback creation failed st=0x%08x\n", st);
        return;
    }
    g_GpuThermProfileReg = ExRegisterCallback(g_GpuThermProfileObj, HwThermalProfileCallback, NULL);
    if (!g_GpuThermProfileReg) {
        LogPrint("hw: thermal callback registration failed\n");
        ObDereferenceObject(g_GpuThermProfileObj);
        g_GpuThermProfileObj = NULL;
        return;
    }
    RtlInitUnicodeString(&name, L"\\Callback\\ElishGpuThermalProfileReq");
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    st = ExCreateCallback(&req, &oa, TRUE, TRUE);
    if (NT_SUCCESS(st)) {
        ExNotifyCallback(req, (PVOID)(ULONG_PTR)0x54485251U, NULL);
        ObDereferenceObject(req);
    } else {
        LogPrint("hw: thermal resync creation failed st=0x%08x\n", st);
    }
}

static VOID HwStopThermalProfileLocked(VOID)
{
    if (g_GpuThermProfileReg) {
        ExUnregisterCallback(g_GpuThermProfileReg);
        g_GpuThermProfileReg = NULL;
    }
    if (g_GpuThermProfileObj) {
        ObDereferenceObject(g_GpuThermProfileObj);
        g_GpuThermProfileObj = NULL;
    }
}

BOOLEAN HwStart(VOID)
{
    BOOLEAN ok;
    if (g_HwReady) return TRUE;
    KeWaitForSingleObject(&g_HwLock, Executive, KernelMode, FALSE, NULL);
    /* Read the GPU clock ceiling (Parameters\GpuMaxClockMHz) before the DCVS
     * worker starts so the governor honours it from the first vote. */
    HwInitGpuMaxClockLocked();
    ok = HwStartLocked();
    if (ok) HwStartThermalProfileLocked();
    KeReleaseMutex(&g_HwLock, FALSE);
    if (ok) {
        HwDcvsThreadStart();
    }
    return ok;
}

VOID HwHaltForCleanup(VOID)
{
    HwDcvsThreadStop();
    KeWaitForSingleObject(&g_HwLock, Executive, KernelMode, FALSE, NULL);
    if (g_HwReady || g_Cb0Active) {
        HaltCpLocked();
        g_HwReady = FALSE;
        (void)DisableCb0Locked();
    }
    KeReleaseMutex(&g_HwLock, FALSE);
}

VOID HwStop(VOID)
{
    HwDcvsThreadStop();
    KeWaitForSingleObject(&g_HwLock, Executive, KernelMode, FALSE, NULL);
    HwStopThermalProfileLocked();
    HwStopLocked();
    KeReleaseMutex(&g_HwLock, FALSE);
}

BOOLEAN   HwReady(VOID)           { return g_HwReady; }
BOOLEAN   HwWedged(VOID)          { return g_HwWedged; }
ULONG     HwFaultCount(VOID)      { return g_FaultCount; }
ULONG     HwSuspendCount(VOID)    { return (ULONG)InterlockedCompareExchange(&g_SuspendCount, 0, 0); }
BOOLEAN   HwSplitPagetables(VOID) { return g_SplitPagetables; }
ULONGLONG HwKernVaBase(VOID)      { return g_KernVaBase; }
ULONGLONG HwUserVaEnd(VOID)       { return g_SplitPagetables ? A650_VA_USER_END_SPLIT : A650_VA_USER_END_LEGACY; }

VOID HwGetLastFaultInfo(A650_FAULT_INFO *Out)
{
    if (Out == NULL) return;
    KeWaitForSingleObject(&g_HwLock, Executive, KernelMode, FALSE, NULL);
    *Out = g_LastFaultInfo;
    KeReleaseMutex(&g_HwLock, FALSE);
}

/* Mainline a6xx_gpu_state_get() / devcoredump equivalent: captures full RBBM/CP/IB/GMU/SMMU/UCHE
 * state + all 4 rings + surrounding 64 PM4 ring dwords and writes to %PUBLIC%\elish-gpu\adreno650_crash.log */
static VOID HwWriteCrashFile(PCSTR Text, ULONG Len)
{
    HANDLE hFile = NULL;
    OBJECT_ATTRIBUTES oa;
    HANDLE dir;
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"adreno650_crash.log");
    IO_STATUS_BLOCK iosb;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Text == NULL || Len == 0u) return;
    if (!NT_SUCCESS(LogOpenDirectory(&dir))) return;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE | OBJ_DONT_REPARSE, dir, NULL);
    if (NT_SUCCESS(ZwCreateFile(&hFile, FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | READ_CONTROL | SYNCHRONIZE, &oa, &iosb, NULL,
                                FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                FILE_OPEN_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH,
                                NULL, 0))) {
        if (iosb.Information == FILE_CREATED || LogIsKernelFile(hFile)) {
            (void)ZwWriteFile(hFile, NULL, NULL, NULL, &iosb, (PVOID)Text, Len, NULL, NULL);
            (void)ZwFlushBuffersFile(hFile, &iosb);
        }
        ZwClose(hFile);
    }
    ZwClose(dir);
}

static VOID HwDumpFaultStateLocked(PCSTR Reason, ULONG ErrStatus)
{
    if (g_Smmu == NULL || g_Kgsl == NULL) return;
    ULONG fsr = R32(g_Smmu, CB0_OFF + 0x58u);
    ULONGLONG faultAddr = ((ULONGLONG)R32(g_Smmu, CB0_OFF + 0x64u) << 32) | R32(g_Smmu, CB0_OFF + 0x60u);
    ULONG fsynr0 = R32(g_Smmu, CB0_OFF + 0x68u);
    ULONG fsynr1 = R32(g_Smmu, CB0_OFF + 0x6Cu);
    ULONGLONG hwTtbr0Raw = ((ULONGLONG)R32(g_Smmu, CB0_OFF + 0x24u) << 32) | R32(g_Smmu, CB0_OFF + 0x20u);
    ULONGLONG hwTtbr0Pa = hwTtbr0Raw & 0x0000FFFFFFFFFFFFULL;
    USHORT hwAsid = (USHORT)(hwTtbr0Raw >> 48);
    ULONG uchePf = KgslR32(REG_A7XX_UCHE_CLIENT_PF);
    ULONG rbbmSt = KgslR32(0x0210u);
    ULONG rbbmSt1 = KgslR32(0x0211u);
    ULONG rbbmSt2 = KgslR32(0x0212u);
    ULONG rbbmSt3 = KgslR32(0x0213u);
    ULONG rbbmInt = KgslR32(0x0201u);
    ULONG rbbmMask = KgslR32(0x0038u);
    ULONG lastFault = g_LastRbbmFault;
    ULONG effErr = (ErrStatus != 0u) ? ErrStatus : g_PendingErrStatus;
    ULONG cpRptr = KgslR32(0x0806u);
    ULONG cpWptr = KgslR32(0x0807u);
    ULONG cpInt = KgslR32(0x0823u);
    ULONG savedCpInt = (ULONG)InterlockedExchange(&g_LastTimeoutCpInt, 0);
    if (cpInt == 0u && savedCpInt != 0u) {
        cpInt = savedCpInt;
    }
    ULONG cpHwFault = KgslR32(0x0821u);
    ULONG cpProtSt = KgslR32(0x0824u);
    ULONG cpStat1 = KgslR32(0x0825u);
    ULONG cpCtxCntl = KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_CNTL);
    ULONG cpCtxLvl = KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_LEVEL_STATUS);
    ULONGLONG ib1Base = ((ULONGLONG)KgslR32(0x0929u) << 32) | KgslR32(0x0928u);
    ULONG ib1Rem = KgslR32(0x092Au);
    ULONGLONG ib2Base = ((ULONGLONG)KgslR32(0x092Cu) << 32) | KgslR32(0x092Bu);
    ULONG ib2Rem = KgslR32(0x092Du);
    /* A650 BV pipe diagnostics (exact offsets from mainline a6xx.xml) */
    ULONG bvProtSt = KgslR32(0x0A61u);
    ULONG bvHwFault = KgslR32(0x0A64u);
    ULONG bvRptr = KgslR32(0x0A66u);
    ULONGLONG bvIb1Base = ((ULONGLONG)KgslR32(0x0A6Eu) << 32) | KgslR32(0x0A6Du);
    ULONG bvIb1Rem = KgslR32(0x0A70u);
    ULONGLONG bvIb2Base = ((ULONGLONG)KgslR32(0x0A72u) << 32) | KgslR32(0x0A71u);
    ULONG bvIb2Rem = KgslR32(0x0A74u);
    ULONG gmuFence = g_Gmu ? GmuDwR32(0x23B10u) : 0u;
    const char *block = A650DecodeFaultBlock(fsynr1, uchePf);
    const char *type = (fsr & (1u << 1)) ? "TRANSLATION" :
                       (fsr & (1u << 3)) ? "PERMISSION"  :
                       (fsr & (1u << 4)) ? "EXTERNAL"    : "NONE";
    const char *dir  = (fsynr0 & (1u << 4)) ? "WRITE" : "READ";

    g_LastFaultInfo.Count = g_FaultCount;
    g_LastFaultInfo.Fsr = fsr;
    g_LastFaultInfo.Far = faultAddr;
    g_LastFaultInfo.Fsynr0 = fsynr0;
    g_LastFaultInfo.Fsynr1 = fsynr1;
    g_LastFaultInfo.UcheClientPf = uchePf;
    g_LastFaultInfo.RbbmStatus = rbbmSt;
    g_LastFaultInfo.CpRptr = cpRptr;
    g_LastFaultInfo.ActiveAsid = hwAsid ? hwAsid : g_ActiveAsid;
    g_LastFaultInfo.ActiveTtbr0 = hwTtbr0Pa ? hwTtbr0Pa : g_ActiveTtbr0Pa;
    RtlStringCbCopyA(g_LastFaultInfo.BlockName, sizeof(g_LastFaultInfo.BlockName), block);

    if (fsr != 0u) {
        W32(g_Smmu, CB0_OFF + 0x58u, fsr); /* W1C clear CB0_FSR */
    }
    LogPrint("hw: fault(%s) hwTtbr0=0x%llx hwAsid=%u errSt=0x%x lastRbbm=0x%x iova=0x%llx dir=%s type=%s source=%s fsr=0x%x fsynr0=0x%x fsynr1=0x%x uchePf=0x%x rbbm=0x%x rptr=0x%x\n",
             Reason, hwTtbr0Pa, (ULONG)hwAsid, effErr, lastFault, faultAddr, dir, type, block,
             fsr, fsynr0, fsynr1, uchePf, rbbmSt, cpRptr);

    /* Full mainline-style devcoredump written to %PUBLIC%\elish-gpu\adreno650_crash.log */
    PCHAR dump = (PCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, 12288u, A650_POOL_TAG);
    if (dump != NULL) {
        SIZE_T pos = 0;
        CHAR *end = dump;
        SIZE_T rem = 12288u;
        ULONGLONG hwRbBase = ((ULONGLONG)KgslR32(0x0801u) << 32) | KgslR32(0x0800u);
        ULONG hwRing = g_CurRing;
        for (ULONG r = 0; r < g_ActiveRings; r++) {
            ULONGLONG rbase = g_KernVaBase + A650_OFF_RING + (ULONGLONG)r * A650_RING_STRIDE_BYTES;
            if (hwRbBase == rbase) {
                hwRing = r;
                break;
            }
        }
        ULONGLONG swSmmuReg = ((ULONGLONG)KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_HI) << 32) |
                              KgslR32(REG_A7XX_CP_CONTEXT_SWITCH_SMMU_INFO_LO);
        (void)RtlStringCbPrintfExA(end, rem, &end, &rem, 0,
            "=== Adreno 650 GPU Crash State (reason=%s, faults=%u, curRing=%u, nextRing=%u, hwRing=%u, pState=%ld, preempts=%ld, preemptFaults=%ld, errIrqs=%ld) ===\r\n"
            "RBBM: status=0x%08x st1=0x%08x st2=0x%08x st3=0x%08x int0=0x%08x mask0=0x%08x errSt=0x%08x lastRbbm=0x%08x\r\n"
            "CP:   rptr=0x%04x wptr=0x%04x cpInt=0x%08x hwFault=0x%08x protSt=0x%08x stat1=0x%08x ctxCntl=0x%08x ctxLvl=0x%08x smmuInfoReg=0x%016llx\r\n"
            "BV:   rptr=0x%04x hwFault=0x%08x protSt=0x%08x ib1=0x%016llx rem=0x%x | ib2=0x%016llx rem=0x%x\r\n"
            "IB:   ib1=0x%016llx rem=0x%x | ib2=0x%016llx rem=0x%x | gmuFence=0x%08x\r\n"
            "SMMU: hwTtbr0=0x%016llx hwAsid=%u swTtbr0=0x%016llx swAsid=%u fsr=0x%08x far=0x%016llx fsynr0=0x%08x fsynr1=0x%08x (%s %s %s) uchePf=0x%08x\r\n",
            Reason, g_FaultCount, g_CurRing, g_NextRing, hwRing, InterlockedCompareExchange(&g_PreemptState, 0, 0),
            g_PreemptCount, g_PreemptFaults, g_ErrIrqCount,
            rbbmSt, rbbmSt1, rbbmSt2, rbbmSt3, rbbmInt, rbbmMask, effErr, lastFault,
            cpRptr, cpWptr, cpInt, cpHwFault, cpProtSt, cpStat1, cpCtxCntl, cpCtxLvl, swSmmuReg,
            bvRptr, bvHwFault, bvProtSt, bvIb1Base, bvIb1Rem, bvIb2Base, bvIb2Rem,
            ib1Base, ib1Rem, ib2Base, ib2Rem, gmuFence,
            hwTtbr0Pa, (ULONG)hwAsid, g_ActiveTtbr0Pa, (ULONG)g_ActiveAsid,
            fsr, faultAddr, fsynr0, fsynr1, dir, type, block, uchePf);
        for (ULONG r = 0; r < g_ActiveRings; r++) {
            ULONG rd = g_MemptrsVa ? g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BR] : 0u;
            ULONG bvDone = g_MemptrsVa ? g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BV] : 0u;
            ULONG rp = g_MemptrsVa ? g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_RPTR] : 0u;
            ULONG bvrp = g_MemptrsVa ? g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_BV_RPTR] : 0u;
            ULONGLONG memTt = g_MemptrsVa
                ? (((ULONGLONG)g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_TTBR0_LO + 1u] << 32) |
                   (ULONGLONG)g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_TTBR0_LO]) : 0ULL;
            A650_CP_SMMU_INFO *si = g_PreemptSmmuVa
                ? (A650_CP_SMMU_INFO *)((PUCHAR)g_PreemptSmmuVa + (SIZE_T)r * PAGE_SIZE) : NULL;
            ULONGLONG siTt = si ? si->ttbr0 : 0ULL;
            ULONG recErr = g_PreemptRecVa[r] ? g_PreemptRecVa[r]->err_no : 0u;
            ULONG recRp  = g_PreemptRecVa[r] ? g_PreemptRecVa[r]->rptr : 0u;
            ULONG recWp  = g_PreemptRecVa[r] ? g_PreemptRecVa[r]->wptr : 0u;
            (void)RtlStringCbPrintfExA(end, rem, &end, &rem, 0,
                "RING[%u]: rptr=0x%04x bvRptr=0x%04x wptr=0x%04x sub=%u done=%u bvDone=%u ttbr0=0x%llx asid=%u memTt=0x%llx sinfoTt=0x%llx rec[err=%u r=0x%x w=0x%x]\r\n",
                r, rp, bvrp, g_RingWptr[r], g_RingSubmittedFence[r], rd, bvDone, g_RingTtbr0Pa[r], (ULONG)g_RingAsid[r],
                memTt, siTt, recErr, recRp, recWp);
        }
        if (hwRing < A650_NR_RINGS && g_RingVa[hwRing] != NULL) {
            ULONG baseIdx = (cpRptr - 32u) & KGSL_RING_MASK;
            (void)RtlStringCbPrintfExA(end, rem, &end, &rem, 0, "RING[%u] PM4 around rptr=0x%04x:\r\n", hwRing, cpRptr);
            for (ULONG i = 0; i < 64u && rem > 64u; i += 4u) {
                ULONG idx = (baseIdx + i) & KGSL_RING_MASK;
                (void)RtlStringCbPrintfExA(end, rem, &end, &rem, 0,
                    "  [%04x] %08x %08x %08x %08x\r\n", idx,
                    g_RingVa[hwRing][idx],
                    g_RingVa[hwRing][(idx + 1u) & KGSL_RING_MASK],
                    g_RingVa[hwRing][(idx + 2u) & KGSL_RING_MASK],
                    g_RingVa[hwRing][(idx + 3u) & KGSL_RING_MASK]);
            }
        }
        if (ib1Base != 0ULL && KeGetCurrentIrql() == PASSIVE_LEVEL && hwRing < A650_NR_RINGS) {
            ULONG ibDw[16];
            ULONGLONG readTtbr0 = (hwTtbr0Pa != 0ULL) ? hwTtbr0Pa : g_RingTtbr0Pa[hwRing];
            ULONG got = MsmReadIovaDwords(readTtbr0, ib1Base, ibDw, 16u);
            if (got == 0u && readTtbr0 != g_RingTtbr0Pa[hwRing]) {
                got = MsmReadIovaDwords(g_RingTtbr0Pa[hwRing], ib1Base, ibDw, 16u);
            }
            if (got > 0u) {
                (void)RtlStringCbPrintfExA(end, rem, &end, &rem, 0, "IB1[0x%llx] first %u dwords:\r\n", ib1Base, got);
                for (ULONG i = 0; i < got && rem > 64u; i += 4u) {
                    (void)RtlStringCbPrintfExA(end, rem, &end, &rem, 0,
                        "  [+%02x] %08x %08x %08x %08x\r\n", i,
                        ibDw[i], (i + 1u < got) ? ibDw[i + 1u] : 0u,
                        (i + 2u < got) ? ibDw[i + 2u] : 0u, (i + 3u < got) ? ibDw[i + 3u] : 0u);
                }
            }
            /* Also dump IB1 around current execution offset (size - rem, including tail when rem==0) and IB2 if active */
            if (g_RingVa[hwRing] != NULL) {
                ULONG ib1Total = 0u;
                ULONG scanBase = (cpRptr - 32u) & KGSL_RING_MASK;
                for (ULONG i = 0u; i < 48u; i++) {
                    ULONG idx = (scanBase + i) & KGSL_RING_MASK;
                    if ((g_RingVa[hwRing][idx] & 0xFFFF0000u) == 0x70BF0000u) {
                        ULONGLONG cand = ((ULONGLONG)g_RingVa[hwRing][(idx + 2u) & KGSL_RING_MASK] << 32) |
                                         (ULONGLONG)g_RingVa[hwRing][(idx + 1u) & KGSL_RING_MASK];
                        if (cand == ib1Base) {
                            ib1Total = g_RingVa[hwRing][(idx + 3u) & KGSL_RING_MASK];
                        }
                    }
                }
                if (ib1Total >= ib1Rem && ib1Total > 0u) {
                    ULONG curOff = ib1Total - ib1Rem;
                    ULONG startDw = (ib1Rem == 0u)
                                    ? ((ib1Total > 16u) ? (ib1Total - 16u) : 0u)
                                    : ((curOff >= 8u) ? (curOff - 8u) : 0u);
                    ULONG gotCur = MsmReadIovaDwords(readTtbr0, ib1Base + (ULONGLONG)startDw * 4ULL, ibDw, 16u);
                    if (gotCur > 0u) {
                        (void)RtlStringCbPrintfExA(end, rem, &end, &rem, 0,
                            "IB1[0x%llx] around cur=0x%x (total=0x%x rem=0x%x):\r\n",
                            ib1Base, curOff, ib1Total, ib1Rem);
                        for (ULONG i = 0; i < gotCur && rem > 64u; i += 4u) {
                            (void)RtlStringCbPrintfExA(end, rem, &end, &rem, 0,
                                "  [+%03x] %08x %08x %08x %08x\r\n", startDw + i,
                                ibDw[i], (i + 1u < gotCur) ? ibDw[i + 1u] : 0u,
                                (i + 2u < gotCur) ? ibDw[i + 2u] : 0u, (i + 3u < gotCur) ? ibDw[i + 3u] : 0u);
                        }
                    }
                }
            }
            if (ib2Base != 0ULL) {
                ULONG ib2Dw[24];
                ULONG got2 = MsmReadIovaDwords(readTtbr0, ib2Base, ib2Dw, 24u);
                if (got2 > 0u) {
                    (void)RtlStringCbPrintfExA(end, rem, &end, &rem, 0, "IB2[0x%llx] first %u dwords:\r\n", ib2Base, got2);
                    for (ULONG i = 0; i < got2 && rem > 64u; i += 4u) {
                        (void)RtlStringCbPrintfExA(end, rem, &end, &rem, 0,
                            "  [+%02x] %08x %08x %08x %08x\r\n", i,
                            ib2Dw[i], (i + 1u < got2) ? ib2Dw[i + 1u] : 0u,
                            (i + 2u < got2) ? ib2Dw[i + 2u] : 0u, (i + 3u < got2) ? ib2Dw[i + 3u] : 0u);
                    }
                }
            }
        }
        pos = (SIZE_T)(end - dump);
        HwWriteCrashFile(dump, (ULONG)pos);
        ExFreePoolWithTag(dump, A650_POOL_TAG);
    }
}

/* Mainline Linux a6xx_gpu_keepalive_vote() + irq_poll_fence() (a6xx_gpu.c:1875, a6xx_gmu.xml):
 *   REG_A6XX_GMU_GMU_PWR_COL_KEEPALIVE = 0x1F8C3 (dword)
 *   REG_A6XX_GMU_AO_AHB_FENCE_CTRL     = 0x23B10 (dword)
 *   REG_A6XX_GMU_AHB_FENCE_STATUS      = 0x23B13 (dword) */
static BOOLEAN HwKeepaliveVote(BOOLEAN On)
{
    if (g_Gmu == NULL || !g_IfpcEnabled) {
        return TRUE;
    }
    if (!On) {
        HwKeepaliveRefUpdate(FALSE);
        return TRUE;
    }
    HwKeepaliveRefUpdate(TRUE);
    for (ULONG t = 0; t < 2000u; t++) {
        if (GmuDwR32(0x23B10u) == 0u) {
            return TRUE;
        }
        StallUs(1u);
    }
    HwKeepaliveRefUpdate(FALSE);
    return FALSE;
}

BOOLEAN HwRecover(VOID)
{
    BOOLEAN ok;
    if (InterlockedCompareExchange(&g_HwLowPower, 0, 0) != 0) {
        LogPrint("hw: HwRecover skipped (low power)\n");
        return TRUE;
    }
    KeWaitForSingleObject(&g_HwLock, Executive, KernelMode, FALSE, NULL);
    LogPrint("hw: attempting full GPU reset/recovery (mainline a6xx_recover)...\n");
    if (g_HwReady && HwKeepaliveVote(TRUE)) {
        ULONG errSnap = InterlockedExchange((volatile LONG *)&g_PendingErrStatus, 0);
        HwDumpFaultStateLocked("recover", errSnap);
        (void)HwKeepaliveVote(FALSE);
    }
    /* Preserve user per-process TTBR0 page tables + g_DefaultAs across reset (mainline a6xx_recover) */
    HwStopLockedEx(TRUE);
    ok = HwStartLocked();
    KeReleaseMutex(&g_HwLock, FALSE);
    if (ok) {
        MsmRemapAllBos();
        HwWakeFenceWaiters(TRUE);
    }
    LogFlush();
    return ok;
}

ULONGLONG HwTimestamp(VOID)
{
    if (g_HwReady) {
        /* Callers include both DIRQL VSync ISRs (serialized by DxgkCbSynchronizeExecution)
         * and PASSIVE_LEVEL queries (ddi.c/msm.c, guarded by g_HwMemRundown). */
        BOOLEAN acquired = FALSE;
        if (KeGetCurrentIrql() <= DISPATCH_LEVEL) {
            acquired = HwAcquireMemRef();
            if (!acquired) {
                return (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
            }
        }
        volatile UCHAR *gmu = g_Gmu;
        if (g_HwReady && gmu != NULL) {
            ULONG hi0, lo, hi1;
            do {
                hi0 = R32(gmu, GMU_ALWAYS_ON_CNT_H);
                lo  = R32(gmu, GMU_ALWAYS_ON_CNT_L);
                hi1 = R32(gmu, GMU_ALWAYS_ON_CNT_H);
            } while (hi0 != hi1);
            if (acquired) HwReleaseMemRef();
            return ((ULONGLONG)hi0 << 32) | lo;
        }
        if (acquired) HwReleaseMemRef();
    }
    return (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
}

ULONG HwCompletedFence(VOID)
{
    ULONG result = 0u;
    if (!g_HwReady || !HwAcquireMemRef()) return 0u;
    volatile ULONG *memptrs = g_MemptrsVa;
    ULONG activeRings = g_ActiveRings;
    if (activeRings > A650_NR_RINGS) activeRings = A650_NR_RINGS;
    if (g_HwReady && memptrs != NULL) {
        DmbSy();
        result = HwCompletedFenceWithMemptrs(memptrs, activeRings);
    }
    HwReleaseMemRef();
    return result;
}

ULONG HwLastSubmittedFence(VOID)
{
    return (ULONG)InterlockedCompareExchange(&g_LastSubmittedFence, 0, 0);
}

/* Low two bits identify the physical FIFO, even with preemption disabled.
 * A ring reset invalidates outstanding FIFO ordering proofs. */
ULONG HwQueueTag(ULONG Prio)
{
    ULONG gen = (ULONG)InterlockedCompareExchange(&g_QueueGeneration, 0, 0);
    ULONG ring = g_ActiveRings > 1u ? A650SchedClampPrio(Prio) : 0u;
    return (gen << 2) | ring;
}

ULONG HwRingLastSubmittedFence(ULONG Ring)
{
    ULONG r = (g_ActiveRings > 1u) ? A650SchedClampPrio(Ring) : 0u;
    return (ULONG)InterlockedCompareExchange((volatile LONG *)&g_RingSubmittedFence[r], 0, 0);
}

ULONG HwRecoveryEpoch(VOID)
{
    return (ULONG)InterlockedCompareExchange(&g_QueueGeneration, 0, 0);
}

ULONG HwMaxRingSubmittedFence(VOID)
{
    ULONG active = g_ActiveRings;
    ULONG maxSub = (ULONG)InterlockedCompareExchange(&g_LastSubmittedFence, 0, 0);
    if (active > A650_NR_RINGS) active = A650_NR_RINGS;
    for (ULONG r = 0u; r < active; r++) {
        ULONG sub = (ULONG)InterlockedCompareExchange((volatile LONG *)&g_RingSubmittedFence[r], 0, 0);
        if (sub != 0u && (maxSub == 0u || (LONG)(sub - maxSub) > 0)) {
            maxSub = sub;
        }
    }
    return maxSub;
}

BOOLEAN HwIsFenceDonePublic(ULONG Fence)
{
    return HwIsFenceDone(Fence);
}

BOOLEAN HwWaitFenceEx(ULONG Fence, ULONG TimeoutMs, BOOLEAN WedgeOnTimeout)
{
    LARGE_INTEGER freq = { 0 }, t0, now;

    if (Fence == 0 || HwIsFenceDone(Fence)) return TRUE;
    if (TimeoutMs == 0u) {
        return HwIsFenceDone(Fence);
    }
    /* S0ix / display-off low power: GPU/GMU may be power-collapsed by PEP. Never arm
     * fence IRQs, poll GPU registers or run HwRecover here (did hard-hang the SoC). */
    if (InterlockedCompareExchange(&g_HwLowPower, 0, 0) != 0) {
        return TRUE;
    }

    t0 = KeQueryPerformanceCounter(&freq);
    ULONGLONG limitTicks = (freq.QuadPart > 0) ? ((ULONGLONG)TimeoutMs * (ULONGLONG)freq.QuadPart) / 1000ULL : 0ULL;
    ULONGLONG extStepTicks = (freq.QuadPart > 0)
        ? ((ULONGLONG)A650_HANGCHECK_DEFAULT_PERIOD_MS * (ULONGLONG)freq.QuadPart) / 1000ULL
        : 0ULL;

    /* Bound the short completion probe. Never extend elevated-IRQL spins. */
    if (freq.QuadPart > 0) {
        ULONG spinUs = (ELISH_PORT && KeGetCurrentIrql() == PASSIVE_LEVEL &&
                        g_ActiveRings == 1u && !g_FenceIrqCount) ? 120u : 25u;
        ULONGLONG spinLimit = ((ULONGLONG)freq.QuadPart * spinUs) / 1000000ULL;
        if (limitTicks > 0ULL && spinLimit > limitTicks) {
            spinLimit = limitTicks;
        }
        while ((ULONGLONG)(KeQueryPerformanceCounter(NULL).QuadPart - t0.QuadPart) < spinLimit) {
            YieldProcessor();
            if (HwIsFenceDone(Fence)) {
                HwAccountBusyCycles();
                return TRUE;
            }
        }
    }

    /* Mainline Linux msm_gpu.c + a6xx_gpu.c (a6xx_progress): capture initial hardware progress
     * snapshot before blocking so long-running legitimate shaders (e.g. VolumeShaderBM) can
     * earn up to A650_HANGCHECK_PROGRESS_RETRIES (3 x 500 ms) extensions while truly frozen
     * or faulted GPUs trigger immediate HwRecover() with zero extra delay. */
    ULONG prevDoneFence = HwCompletedFence();
    ULONG prevRptr = 0u, prevIb1Rem = 0u;
    ULONGLONG prevIb1Base = 0ULL, prevBusyCycles = 0ULL;
    BOOLEAN hasProgSnap = FALSE;
    ULONG progRetries = 0u;
    if (WedgeOnTimeout && g_HwReady && g_Kgsl != NULL && HwKeepaliveVote(TRUE)) {
        prevRptr       = KgslR32(0x0806u);
        prevIb1Base    = ((ULONGLONG)KgslR32(0x0929u) << 32) | (ULONGLONG)KgslR32(0x0928u);
        prevIb1Rem     = KgslR32(0x092Au);
        prevBusyCycles = HwReadGpuBusyCycles();
        hasProgSnap    = TRUE;
        (void)HwKeepaliveVote(FALSE);
    }

    if (g_FenceEventInit && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        A650_FENCE_WAITER waiter;
        KLOCK_QUEUE_HANDLE lq;
        BOOLEAN done = FALSE;

        KeInitializeEvent(&waiter.Event, NotificationEvent, FALSE);
        waiter.TargetFence = Fence;

        KeAcquireInStackQueuedSpinLock(&g_FenceWaiterLock, &lq);
        InsertTailList(&g_FenceWaiterList, &waiter.Link);
        InterlockedIncrement(&g_FenceWaiters);
        if (HwIsFenceDone(Fence)) {
            RemoveEntryList(&waiter.Link);
            InterlockedDecrement(&g_FenceWaiters);
            done = TRUE;
        }
        KeReleaseInStackQueuedSpinLock(&lq);

        if (done) {
            return TRUE;
        }

        for (;;) {
            if (HwIsFenceDone(Fence)) {
                done = TRUE;
                break;
            }
            now = KeQueryPerformanceCounter(NULL);
            ULONGLONG elapsed = (ULONGLONG)(now.QuadPart - t0.QuadPart);
            if (limitTicks > 0ULL && elapsed >= limitTicks) {
                if (WedgeOnTimeout && hasProgSnap && extStepTicks > 0ULL &&
                    progRetries < A650_HANGCHECK_PROGRESS_RETRIES &&
                    g_HwReady && g_Kgsl != NULL && HwKeepaliveVote(TRUE)) {
                    ULONG curDone      = HwCompletedFence();
                    ULONG curRptr      = KgslR32(0x0806u);
                    ULONGLONG curIb1   = ((ULONGLONG)KgslR32(0x0929u) << 32) | (ULONGLONG)KgslR32(0x0928u);
                    ULONG curIb1Rem    = KgslR32(0x092Au);
                    ULONGLONG curBusy  = HwReadGpuBusyCycles();
                    ULONG rbbmStatus   = KgslR32(0x0210u);
                    ULONG rbbmInt0     = KgslR32(0x0201u);
                    ULONG cpInt        = KgslR32(0x0823u);
                    (void)HwKeepaliveVote(FALSE);
                    if (A650HangcheckShouldExtend(prevDoneFence, curDone,
                                                  prevRptr, curRptr,
                                                  prevIb1Base, curIb1,
                                                  prevIb1Rem, curIb1Rem,
                                                  prevBusyCycles, curBusy,
                                                  rbbmStatus, rbbmInt0, cpInt,
                                                  progRetries)) {
                        progRetries++;
                        LogPrint("hw: WAIT_FENCE(%u) mainline progress retry %u/%u (done=%u->%u rptr=%x->%x status=%x busy+%llu)\n",
                                 Fence, progRetries, A650_HANGCHECK_PROGRESS_RETRIES,
                                 prevDoneFence, curDone, prevRptr, curRptr, rbbmStatus,
                                 (curBusy >= prevBusyCycles) ? (curBusy - prevBusyCycles) : 0ULL);
                        prevDoneFence  = curDone;
                        prevRptr       = curRptr;
                        prevIb1Base    = curIb1;
                        prevIb1Rem     = curIb1Rem;
                        prevBusyCycles = curBusy;
                        limitTicks     = elapsed + extStepTicks;
                        continue;
                    }
                }
                break;
            }
            /* Race-free on-demand one-shot IRQ arm sequence:
             * 1. Reset waiter event BEFORE arming BIT(20) so an ISR+DPC firing right after
             *    HwArmFenceIrq() leaves waiter.Event signaled.
             * 2. Arm BIT(20) at DIRQL (clears stale BIT(20), unmasks BIT(20)).
             * 3. Re-check HwIsFenceDone(Fence) BEFORE sleeping -> zero lost-wakeup window! */
            KeResetEvent(&waiter.Event);
            BOOLEAN polling = FALSE;
#if ELISH_PORT
            KeAcquireInStackQueuedSpinLock(&g_FenceWaiterLock, &lq);
            polling = HwArmFencePollLocked();
            KeReleaseInStackQueuedSpinLock(&lq);
#endif
            if (!polling && !g_HwLowPower) {
                HwArmFenceIrq();
                HwKickStuckIdlePreempt();
            }
            if (HwIsFenceDone(Fence)) {
                done = TRUE;
                break;
            }
            LARGE_INTEGER waitTo;
            waitTo.QuadPart = -20000LL; /* Backstop for timer teardown or lost IRQ. */
            (void)KeWaitForSingleObject(&waiter.Event, Executive, KernelMode, FALSE, &waitTo);
        }

        KeAcquireInStackQueuedSpinLock(&g_FenceWaiterLock, &lq);
        RemoveEntryList(&waiter.Link);
        InterlockedDecrement(&g_FenceWaiters);
        KeReleaseInStackQueuedSpinLock(&lq);

        if (done || HwIsFenceDone(Fence)) {
            HwAccountBusyCycles();
            return TRUE;
        }
    } else {
        for (;;) {
            if (HwIsFenceDone(Fence)) {
                return TRUE;
            }
            now = KeQueryPerformanceCounter(NULL);
            if (limitTicks > 0ULL && (ULONGLONG)(now.QuadPart - t0.QuadPart) >= limitTicks) {
                break;
            }
            SleepMs(1u);
        }
    }
    if (HwIsFenceDone(Fence)) {
        return TRUE;
    }
    if (WedgeOnTimeout) {
        g_HwWedged = TRUE;
        g_FaultCount++;
        if (g_HwReady && g_Kgsl != NULL && g_Smmu != NULL && HwKeepaliveVote(TRUE)) {
            ULONG cpIntSnap = KgslR32(0x0823u);
            InterlockedExchange(&g_LastTimeoutCpInt, (LONG)cpIntSnap);
            LogPrint("hw: WAIT_FENCE(%u) TIMEOUT (%ums)! done=%u rptr=%x wptr=%x status=%x int=%x cpint=%x sc5=%x sc6=%x sc7=%x ib1=%x:%x rem=%x fsr=%x far=%x:%x fenceCtrl=%x\n",
                     Fence, TimeoutMs, HwCompletedFence(),
                     KgslR32(0x0806u), KgslR32(0x0807u), KgslR32(0x0210u), KgslR32(0x0201u),
                     cpIntSnap, KgslR32(0x0888u), KgslR32(0x0889u), KgslR32(0x088Au),
                     KgslR32(0x0929u), KgslR32(0x0928u), KgslR32(0x092Au),
                     R32(g_Smmu, CB0_OFF + 0x58u),
                     R32(g_Smmu, CB0_OFF + 0x64u), R32(g_Smmu, CB0_OFF + 0x60u),
                     g_Gmu ? GmuDwR32(0x23B10u) : 0u);
            (void)HwKeepaliveVote(FALSE);
        }
        if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
            (void)HwRecover();
        }
    }
    return FALSE;
}

BOOLEAN HwWaitFence(ULONG Fence, ULONG TimeoutMs)
{
    return HwWaitFenceEx(Fence, TimeoutMs, TRUE);
}

/* Mainline Linux msm_gpu_devfreq.c + governor_simpleondemand.c + a6xx_gmu.c + sm8550.dtsi:
 *   - OPP 0..7 -> 220, 295, 348, 401, 475, 550, 615, 680 MHz (GMU PERF_TBL levels 2..9)
 *   - BW levels strictly match sm8550.dtsi opp-peak-kBps:
 *       2136718 -> kDdr[1], 6074218 -> kDdr[3], 10687500 -> kDdr[6],
 *       12449218 -> kDdr[7], 16500000 -> kDdr[9] (ACV perfmode BIT(3) ONLY on kDdr[9])
 *   - Responsive 120 Hz devfreq simple_ondemand (constants in a650_sched.h):
 *       polling_ms = 20, upthreshold = 28%, downdifferential = 10%,
 *       wake-boost floor = OPP4 (475 MHz) for 120 ms,
 *       inactive idle drop = 600 ms -> 124.8 MHz / bw=1 (ACV=0)
 *   - Thermal cooling: 8 gpuss-0..7-thermal sensors (TSENS2 1..8) aggregated into
 *     A650GpuThermalStepProfile (selectable passive/hot trips, 100 ms cadence,
 *     0.5C ADC deadband — prevents 10 ms noise ratcheting straight to 220 MHz). */

static const ULONG     g_Sm8550GpuOppLvl[8] = { 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u };
/* Keep active DDR bandwidth >= level 3 (6.07 GB/s, ACV=0) so 3048x2032@120Hz compositing never bandwidth-starves;
 * truly idle GPU still drops to 124.8 MHz / bw=1 after A650_INACTIVE_PERIOD_MS! */
static const ULONG     g_Sm8550GpuBwLvl[8]  = { 3u, 3u, 3u, 3u, 3u, 6u, 7u, 9u };
static const ULONGLONG g_Sm8550GpuOppHz[8]  = {
    220000000ULL, 295000000ULL, 348000000ULL, 401000000ULL,
    475000000ULL, 550000000ULL, 615000000ULL, 680000000ULL
};

static volatile LONG          g_DcvsOppIdx = 7; /* initial_freq = gpu->fast_rate (680 MHz) */
static ULONG                  g_IdleSavedOppIdx = 0u;
static volatile LONG          g_GpuInactive = 0;
static ULONGLONG              g_DcvsLastBusy = 0;
static LONGLONG               g_DcvsLastQpc = 0;
static volatile LONGLONG      g_LastSubmitQpc = 0;
static ULONGLONG              g_BoostMinHz = 0;
static LONGLONG               g_BoostEndQpc = 0;
static ULONG                  g_DcvsVotes = 0;
static ULONG                  g_IdleDrops = 0;
static ULONG                  g_GpuCoolState = 0; /* aggregated cooling state (0..7) */
static A650_GPU_THERMAL_STATE g_GpuThermState;

static VOID HwDcvsResetStateLocked(VOID)
{
    LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);
    InterlockedExchange(&g_DcvsOppIdx, 7);
    g_IdleSavedOppIdx = 0u;
    InterlockedExchange(&g_GpuInactive, 0);
    InterlockedExchange(&g_DcvsWakeBoostPending, 0);
    g_DcvsLastBusy = HwReadGpuBusyCycles();
    g_DcvsLastQpc = now.QuadPart;
    InterlockedExchange64(&g_LastSubmitQpc, now.QuadPart);
    g_BoostMinHz = 0;
    g_BoostEndQpc = 0;
    g_GpuCoolState = 0;
    A650GpuThermalReset(&g_GpuThermState);
}

/* Read the GPU clock ceiling from Parameters\GpuMaxClockMHz.
 * Valid values are 670 (default), 845 and 940 MHz; anything else falls back to
 * the stock 670 MHz ceiling.  The value is clamped to the highest OPP the GMU
 * perf table advertises (index 9 = 940 MHz). */
static void HwInitGpuMaxClockLocked(VOID)
{
    UNICODE_STRING path, name;
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    ULONG buffer[4], len, mhz = 0;
    PKEY_VALUE_PARTIAL_INFORMATION value = (PKEY_VALUE_PARTIAL_INFORMATION)buffer;
    ULONG opp = 7u;

    RtlInitUnicodeString(&path, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\elishgpu\\Parameters");
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&key, KEY_QUERY_VALUE, &oa))) {
        RtlInitUnicodeString(&name, L"GpuMaxClockMHz");
        if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation, buffer, sizeof(buffer), &len)) &&
            value->Type == REG_DWORD && value->DataLength == sizeof(ULONG)) {
            RtlCopyMemory(&mhz, value->Data, sizeof(mhz));
        }
        ZwClose(key);
    }

    if (mhz >= A650_OPP9_FREQ_HZ / 1000000ULL) {
        opp = 9u;
    } else if (mhz >= A650_OPP8_FREQ_HZ / 1000000ULL) {
        opp = 8u;
    } else {
        opp = 7u;
    }
    InterlockedExchange(&g_GpuMaxOpp, (LONG)opp);
    InterlockedExchange64(&g_GpuMaxFreqHz,
                          (LONGLONG)(opp == 9u ? A650_OPP9_FREQ_HZ :
                                     opp == 8u ? A650_OPP8_FREQ_HZ : A650_MAX_FREQ_HZ));
    LogPrint("hw: GPU clock ceiling = %llu MHz (OPP %u, Parameters\\GpuMaxClockMHz=%u)\n",
             (ULONGLONG)g_GpuMaxFreqHz / 1000000ULL, opp, mhz);
}

ULONGLONG HwGpuMaxFreqHz(VOID)
{
    LONGLONG hz = InterlockedCompareExchange64(&g_GpuMaxFreqHz, 0, 0);
    return (hz > 0) ? (ULONGLONG)hz : A650_MAX_FREQ_HZ;
}

ULONG HwGpuMaxOpp(VOID)
{
    LONG opp = InterlockedCompareExchange(&g_GpuMaxOpp, 0, 0);
    return (opp >= 7 && opp <= 9) ? (ULONG)opp : 7u;
}

static BOOLEAN HwDcvsSendVoteLocked(ULONG GpuLvl, ULONG BwLvl, ULONGLONG FreqHz, PCSTR Label)
{
    if (ELISH_PORT) {
        /* Never vote above the configured ceiling (default 670 MHz). */
        ULONG maxOpp = HwGpuMaxOpp();
        if (GpuLvl > maxOpp) GpuLvl = maxOpp;
    }
    ULONG msg[3] = { 1u, GpuLvl, BwLvl };
    ULONG seq = g_HfiSeq++;
    if (seq == 0u || seq > 0x0FFFu) { g_HfiSeq = 8u; seq = 8u; }
    if (HfiSendWait(g_HfiVa, seq, 30u, msg, 3u, Label)) {
        InterlockedExchange64(&g_CurrentFreqHz, (LONGLONG)FreqHz);
        return TRUE;
    }
    return FALSE;
}

static ULONG HwFreqToOppIdx(ULONGLONG DesiredHz, ULONG MaxAllowedOpp)
{
    ULONG idx = 0u;
    for (ULONG i = 0u; i < 8u; i++) {
        idx = i;
        if (g_Sm8550GpuOppHz[i] >= DesiredHz) {
            break;
        }
    }
    if (idx > MaxAllowedOpp) {
        idx = MaxAllowedOpp;
    }
    return idx;
}

/* SM8250 device thermal sensors gpuss-0..7 (TSENS2 sensors 1..8) -> A650GpuThermalStepProfile */
static BOOLEAN HwUpdateGpuThermalLocked(PLONG OutPeakMc)
{
    LONG peak = 20000;
    BOOLEAN anyValid = FALSE;

    if (g_Tsens2 == NULL) {
        if (OutPeakMc) *OutPeakMc = peak;
        return FALSE;
    }

    /* SM8250 tsens0 sensor 15 = gpuss-0-usr (0x00A0 + 15*4 = 0x00DC) */
    {
        ULONG r = R32(g_Tsens2, 0x00A0u + 15u * 4u);
        if (r != 0xFFFFFFFFu && (r & (1u << 21)) != 0u) {
            ULONG f = r & 0x0FFFu;
            LONG deci = (f & 0x800u) ? ((LONG)f - 0x1000) : (LONG)f;
            LONG cur = deci * 100;
            if (cur > -40000 && cur < 130000) {
                peak = cur;
                anyValid = TRUE;
            }
        }
    }

    if (!anyValid) {
        if (OutPeakMc) *OutPeakMc = 20000;
        return FALSE;
    }

    LARGE_INTEGER freq = { 0 }, now = KeQueryPerformanceCounter(&freq);
    uint64_t nowMs = (freq.QuadPart > 0)
        ? ((uint64_t)now.QuadPart * 1000ULL) / (uint64_t)freq.QuadPart
        : 0ULL;
    uint32_t cool = 0u;
    uint32_t profile = (uint32_t)InterlockedCompareExchange(&g_GpuThermProfile, 0, 0);
    int passive = A650GpuThermalStepProfile(&g_GpuThermState, (int32_t)peak, nowMs, profile, &cool);
    g_GpuCoolState = (ULONG)cool;
    if (OutPeakMc) *OutPeakMc = peak;
    return passive ? TRUE : FALSE;
}

/* Lock-free submit hook (mainline msm_devfreq_active() + msm_devfreq_boost(gpu, 2)):
 * Never acquires g_DcvsLock or blocks HwSubmitPrioEx on GMU HFI polling; signals HwDcvsThread
 * immediately whenever waking from deep idle OR after an idle gap >= 50 ms at low OPP (< 475 MHz). */
static VOID HwDcvsOnSubmitFast(VOID)
{
    LARGE_INTEGER freq = { 0 }, now = KeQueryPerformanceCounter(&freq);
    LONGLONG prevQpc = InterlockedExchange64(&g_LastSubmitQpc, now.QuadPart);
#if ELISH_PORT
    /* Every real GPU submit extends the OPP7 (670 MHz) window and wakes the DCVS worker
     * only if the GPU is not already pinned at OPP7. Keeping the window rolling from
     * each submit/flip removes the previous 400 ms cliff during continuous rendering. */
    HwNoteGpuActivity();
    UNREFERENCED_PARAMETER(prevQpc);
    return;
#endif
    LONG inactive = InterlockedCompareExchange(&g_GpuInactive, 0, 0);
    ULONG curOpp = (ULONG)InterlockedCompareExchange(&g_DcvsOppIdx, 0, 0);
    ULONGLONG idleGapMs = 0ULL;

    if (prevQpc > 0 && now.QuadPart > prevQpc && freq.QuadPart > 0) {
        idleGapMs = ((ULONGLONG)(now.QuadPart - prevQpc) * 1000ULL) / (ULONGLONG)freq.QuadPart;
    }
    if (g_DcvsStopInit) {
        if (A650DcvsShouldWakeBoost((int)inactive, curOpp, idleGapMs, A650_DEVFREQ_POLL_MS)) {
            if (InterlockedExchange(&g_DcvsWakeBoostPending, 1) == 0) {
                KeSetEvent(&g_DcvsWakeEvent, IO_VIDEO_INCREMENT, FALSE);
            }
        } else if (inactive != 0) {
            KeSetEvent(&g_DcvsWakeEvent, IO_VIDEO_INCREMENT, FALSE);
        }
    }
}

/* Executes under g_DcvsLock on HwDcvsThread (decoupled from g_HwLock submit mutex!) */
static VOID HwDcvsApplyWakeBoostLocked(VOID)
{
    LARGE_INTEGER freq = { 0 }, now = KeQueryPerformanceCounter(&freq);
    if (!g_HwReady || g_HwWedged || g_HfiVa == NULL || g_Sched.active_fstate != 0u) {
        return;
    }
    ULONG maxAllowedOpp = (g_GpuCoolState < 7u) ? (7u - g_GpuCoolState) : 0u;
    LONG wasInactive = InterlockedExchange(&g_GpuInactive, 0);
    ULONG curOpp = (ULONG)InterlockedCompareExchange(&g_DcvsOppIdx, 0, 0);
    ULONG baseIdx = wasInactive ? g_IdleSavedOppIdx : curOpp;
    if (baseIdx > maxAllowedOpp) {
        baseIdx = maxAllowedOpp;
    }
    /* Mainline msm_devfreq_boost(gpu, 2) tuned for 120 Hz UI: OPP4 (475 MHz) floor for 120 ms */
    g_BoostMinHz = A650DcvsWakeBoostMinHz(g_Sm8550GpuOppHz[baseIdx],
                                          g_Sm8550GpuOppHz[A650_DCVS_WAKE_BOOST_OPP_IDX]);
    if (freq.QuadPart > 0) {
        g_BoostEndQpc = now.QuadPart + ((freq.QuadPart * (LONGLONG)A650_DCVS_WAKE_BOOST_MS) / 1000LL);
    }
    ULONG targetIdx = HwFreqToOppIdx(g_BoostMinHz, maxAllowedOpp);
    if (wasInactive || targetIdx > curOpp) {
        if (HwDcvsSendVoteLocked(g_Sm8550GpuOppLvl[targetIdx], g_Sm8550GpuBwLvl[targetIdx],
                                 g_Sm8550GpuOppHz[targetIdx], "DCVS_WAKE")) {
            InterlockedExchange(&g_DcvsOppIdx, (LONG)targetIdx);
        }
    }
    g_DcvsLastQpc = now.QuadPart;
    g_DcvsLastBusy = HwReadGpuBusyCycles();
}

/* Periodic mainline devfreq simple_ondemand (50 ms) + gpuss thermal (10 ms passive) + idle drop.
 * Guarded strictly by g_DcvsLock (mainline df->lock) — NEVER blocks g_HwLock ring submissions! */
static BOOLEAN HwDcvsTickLocked(VOID)
{
    LARGE_INTEGER freq = { 0 }, now;
    LONG peakMc = 20000;
    BOOLEAN passiveActive = FALSE;

    if (!g_HwReady || g_HwWedged || g_HfiVa == NULL || g_Gmu == NULL) {
        return FALSE;
    }

    if (InterlockedExchange(&g_DcvsWakeBoostPending, 0) != 0) {
        HwDcvsApplyWakeBoostLocked();
    }

    passiveActive = HwUpdateGpuThermalLocked(&peakMc);
    if (g_Sched.active_fstate != 0u) {
        return passiveActive;
    }

    now = KeQueryPerformanceCounter(&freq);
    if (freq.QuadPart <= 0) {
        return passiveActive;
    }

    ULONG maxAllowedOpp = (g_GpuCoolState < 7u) ? (7u - g_GpuCoolState) : 0u;
    ULONG curOpp = (ULONG)InterlockedCompareExchange(&g_DcvsOppIdx, 0, 0);

    /* Inactive idle drop -> 124.8 MHz / bw=1 (ACV=0) when GPU idle >= A650_INACTIVE_PERIOD_MS */
    if (InterlockedCompareExchange(&g_GpuInactive, 0, 0) == 0) {
        ULONG lastF = HwLastSubmittedFence();
        LONGLONG lastSubQpc = InterlockedCompareExchange64(&g_LastSubmitQpc, 0, 0);
        if (HwIsFenceDone(lastF) && lastSubQpc > 0 && now.QuadPart > lastSubQpc) {
            ULONGLONG idleUs = ((ULONGLONG)(now.QuadPart - lastSubQpc) * 1000000ULL) / (ULONGLONG)freq.QuadPart;
            if (idleUs >= ((ULONGLONG)A650_INACTIVE_PERIOD_MS * 1000ULL)) {
                g_IdleSavedOppIdx = curOpp;
                if (HwDcvsSendVoteLocked(1u, 1u, 124800000ULL, "DCVS_IDLE")) {
                    InterlockedExchange(&g_GpuInactive, 1);
                    g_IdleDrops++;
                    if (g_IdleDrops <= 8u || (g_IdleDrops % 64u) == 0u) {
                        LogPrint("hw: GPU inactive (%llums) -> 124MHz bw=1 Tgpu=%dC cool=%u drops=%u\n",
                                 idleUs / 1000ULL, (int)(peakMc / 1000), g_GpuCoolState, g_IdleDrops);
                    }
                }
                return passiveActive;
            }
        }
    } else {
        return passiveActive;
    }

    /* Immediate thermal ceiling enforcement even on 10 ms passive ticks */
    if (curOpp > maxAllowedOpp) {
        if (HwDcvsSendVoteLocked(g_Sm8550GpuOppLvl[maxAllowedOpp], g_Sm8550GpuBwLvl[maxAllowedOpp],
                                 g_Sm8550GpuOppHz[maxAllowedOpp], "DCVS_THERM")) {
            InterlockedExchange(&g_DcvsOppIdx, (LONG)maxAllowedOpp);
            curOpp = maxAllowedOpp;
            g_DcvsVotes++;
            LogPrint("hw: thermal throttle Tgpu=%dC cool=%u -> opp=%u (%lluMHz)\n",
                     (int)(peakMc / 1000), g_GpuCoolState, maxAllowedOpp,
                     g_Sm8550GpuOppHz[maxAllowedOpp] / 1000000ULL);
        }
    }

    /* Exact mainline msm_devfreq_profile.polling_ms = 50 ms */
    ULONGLONG curBusy = HwReadGpuBusyCycles();
    if (g_DcvsLastQpc == 0 || now.QuadPart <= g_DcvsLastQpc) {
        g_DcvsLastQpc = now.QuadPart;
        g_DcvsLastBusy = curBusy;
        return passiveActive;
    }
    ULONGLONG elapsedUs = ((ULONGLONG)(now.QuadPart - g_DcvsLastQpc) * 1000000ULL) / (ULONGLONG)freq.QuadPart;
    if (elapsedUs < ((ULONGLONG)A650_DEVFREQ_POLL_MS * 1000ULL)) {
        return passiveActive;
    }
    ULONGLONG dBusy = (curBusy >= g_DcvsLastBusy) ? (curBusy - g_DcvsLastBusy) : 0ULL;
    g_DcvsLastQpc = now.QuadPart;
    g_DcvsLastBusy = curBusy;

    ULONGLONG busyUs = (dBusy * 1000ULL) / 19200ULL; /* 19.2 MHz XO clock -> us */
    if (busyUs > elapsedUs) busyUs = elapsedUs;
    ULONGLONG curHz = g_Sm8550GpuOppHz[curOpp];
    ULONGLONG desiredHz;

    /* Exact mainline drivers/devfreq/governor_simpleondemand.c:57-83 */
    if (busyUs * 100ULL > elapsedUs * A650_DFSO_UPTHRESHOLD) {
        desiredHz = g_Sm8550GpuOppHz[7];
    } else if (busyUs * 100ULL > elapsedUs * (A650_DFSO_UPTHRESHOLD - A650_DFSO_DOWNDIFFERENTIAL)) {
        desiredHz = curHz;
    } else {
        ULONGLONG b = (busyUs * curHz) / elapsedUs;
        desiredHz = (b * 100ULL) / (A650_DFSO_UPTHRESHOLD - (A650_DFSO_DOWNDIFFERENTIAL / 2ULL));
    }

    if (g_BoostMinHz > 0ULL) {
        if (now.QuadPart >= g_BoostEndQpc) {
            g_BoostMinHz = 0ULL;
        } else if (desiredHz < g_BoostMinHz) {
            desiredHz = g_BoostMinHz;
        }
    }

    ULONG targetIdx = HwFreqToOppIdx(desiredHz, maxAllowedOpp);
    static ULONG s_DcvsLowTicks = 0u;
    if (targetIdx < curOpp) {
        /* Down-scaling hysteresis (12 x 20ms = 240ms sustained low busy) prevents
         * single-frame CPU/GC/Present lulls from cliff-diving 680MHz/bw=9 -> 220MHz/bw=3! */
        if (++s_DcvsLowTicks < 12u) {
            targetIdx = curOpp;
        } else {
            s_DcvsLowTicks = 0u;
            if (curOpp > 0u && targetIdx < curOpp - 1u) {
                targetIdx = curOpp - 1u; /* smooth 1-OPP step-down */
            }
        }
    } else {
        s_DcvsLowTicks = 0u;
    }
    if (targetIdx != curOpp) {
        if (HwDcvsSendVoteLocked(g_Sm8550GpuOppLvl[targetIdx], g_Sm8550GpuBwLvl[targetIdx],
                                 g_Sm8550GpuOppHz[targetIdx], "DCVS_GOV")) {
            InterlockedExchange(&g_DcvsOppIdx, (LONG)targetIdx);
            g_DcvsVotes++;
            if (g_DcvsVotes <= 16u || (g_DcvsVotes % 64u) == 0u) {
                ULONGLONG busyPct = (busyUs * 100ULL) / elapsedUs;
                ULONG pllL = (g_Gpucc != NULL) ? R32(g_Gpucc, GPUCC_PLL0_BASE + PLL_OFF_L_VAL) : 0u;
                ULONG pllA = (g_Gpucc != NULL) ? R32(g_Gpucc, GPUCC_PLL0_BASE + PLL_OFF_ALPHA_VAL) : 0u;
                LogPrint("hw: devfreq simple_ondemand busy=%llu%% Tgpu=%dC cool=%u -> opp=%u (%lluMHz bw=%u pll=0x%x/0x%x) votes=%u\n",
                         busyPct, (int)(peakMc / 1000), g_GpuCoolState, targetIdx,
                         g_Sm8550GpuOppHz[targetIdx] / 1000000ULL, g_Sm8550GpuBwLvl[targetIdx],
                         pllL, pllA, g_DcvsVotes);
            }
        }
    }
    return passiveActive;
}

static KSTART_ROUTINE HwDcvsThread;
static VOID HwDcvsThread(PVOID Ctx)
{
    PVOID waits[2] = { &g_DcvsStopEvent, &g_DcvsWakeEvent };
    UNREFERENCED_PARAMETER(Ctx);
    for (;;) {
        uint32_t waitMs = A650_DEVFREQ_POLL_MS;
        KeWaitForSingleObject(&g_DcvsLock, Executive, KernelMode, FALSE, NULL);
        (void)HwDcvsTickLocked();
        waitMs = A650DcvsComputeWaitMs(
            g_HwReady ? 1 : 0,
            g_HwWedged ? 1 : 0,
            g_Sched.active_fstate,
            (InterlockedCompareExchange(&g_GpuInactive, 0, 0) != 0) ? 1 : 0,
            g_GpuCoolState,
            (InterlockedCompareExchange(&g_DcvsWakeBoostPending, 0, 0) != 0) ? 1 : 0);
        KeReleaseMutex(&g_DcvsLock, FALSE);

        if (waitMs == 0u) {
            if (KeReadStateEvent(&g_DcvsStopEvent) != 0) {
                break;
            }
            continue;
        }
        LARGE_INTEGER delay;
        PLARGE_INTEGER pDelay = NULL;
        if (waitMs != A650_DCVS_WAIT_INFINITE) {
            delay.QuadPart = -((LONGLONG)waitMs * 10000LL);
            pDelay = &delay;
        }
        NTSTATUS wt = KeWaitForMultipleObjects(2, waits, WaitAny, Executive, KernelMode, FALSE, pDelay, NULL);
        if (wt == STATUS_WAIT_0) {
            break;
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

typedef struct _A650_SYS_PROC_PERF_INFO {
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG         InterruptCount;
    ULONG         Reserved;
} A650_SYS_PROC_PERF_INFO;

NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(
    ULONG SystemInformationClass,
    PVOID SystemInformation,
    ULONG SystemInformationLength,
    PULONG ReturnLength);

static VOID HwSm8250AutoFreqThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    static const ULONGLONG kEpssBase[3] = { 0x18591000ULL, 0x18592000ULL, 0x18593000ULL };
    static const ULONGLONG kGpuHz[10]   = {
        0ULL, 305000000ULL, 400000000ULL, 441600000ULL, 490000000ULL,
        525000000ULL, 587000000ULL, 670000000ULL, 845000000ULL, 940000000ULL
    };
    volatile UCHAR *epss[3] = { NULL, NULL, NULL };
    ULONG lutMax[3] = { 16u, 17u, 19u };
    ULONG curCpuIdx[3] = { 16u, 17u, 19u };
    A650_SYS_PROC_PERF_INFO prevPerf[8];
    A650_SYS_PROC_PERF_INFO curPerf[8];
    BOOLEAN havePrevPerf = FALSE;
    ULONG curGpuOpp = 6u; /* boot starts at 587 MHz (OPP 6, bw=1) */
    ULONG curGpuBw  = 1u;
    ULONG maxGpuOpp = ELISH_PORT ? HwGpuMaxOpp() : 9u;
    ULONG gpuIdleTicks = 0u;
    ULONG gpuVotes = 0u;
    ULONG tick = 0u;
    LARGE_INTEGER qFreq = { 0 };
    LONGLONG prevGpuQpc = KeQueryPerformanceCounter(&qFreq).QuadPart;
    ULONGLONG prevGpuBusy = HwReadGpuBusyCycles();

    RtlZeroMemory(prevPerf, sizeof(prevPerf));
    for (ULONG d = 0u; d < 3u; d++) {
        epss[d] = MapIo(kEpssBase[d], 0x1000u);
        if (epss[d] != NULL) {
            ULONG prevLval = 0xFFFFFFFFu, prevCc = 0xFFFFFFFFu, m = 0u;
            for (ULONG i = 0u; i < 40u; i++) {
                ULONG row  = R32(epss[d], 0x100u + i * 4u);
                ULONG lval = row & 0xFFu;
                ULONG cc   = (row >> 16) & 7u;
                if (i > 0u && lval == prevLval && cc == prevCc) break;
                prevLval = lval; prevCc = cc;
                if (lval > 0u) m = i;
            }
            if (m > 0u) lutMax[d] = m;
            curCpuIdx[d] = R32(epss[d], 0x320u) & 0xFFu;
        }
    }
    LogPrint("hw: SM8250 CPU/GPU governor: %s GPU 305..%llu MHz, EPSS cpu clusters mapped=%u/%u/%u\n",
             ELISH_PORT ? "Elish EPSS" : "A650",
             kGpuHz[maxGpuOpp] / 1000000ULL,
             epss[0] ? 1u : 0u, epss[1] ? 1u : 0u, epss[2] ? 1u : 0u);

    /* 15 ms tick: CPU EPSS refresh every tick (fast boost on UI bursts), GPU sample every
     * second tick (~30 ms) or immediately on a submit/flip wake event. */
    LARGE_INTEGER waitTicks;
    waitTicks.QuadPart = -150000LL; /* 15 ms */

    InterlockedExchange(&g_HwDcvsParked, 0);
    PVOID waits[2] = { &g_DcvsStopEvent, &g_DcvsWakeEvent };
    for (;;) {
        NTSTATUS wake = KeWaitForMultipleObjects(2, waits, WaitAny, Executive, KernelMode,
                                                 FALSE, &waitTicks, NULL);
        if (wake != STATUS_TIMEOUT && wake != STATUS_WAIT_1) break;
        tick++;
        /* S0ix / display-off low power: never touch GPU/GMU/EPSS registers while the
         * hardware may be power-collapsed by PEP; park until HwExitLowPower(). */
        if (InterlockedCompareExchange(&g_HwLowPower, 0, 0) != 0) {
            InterlockedExchange(&g_HwDcvsParked, 1);
            continue;
        }
        InterlockedExchange(&g_HwDcvsParked, 0);

        /* 1. CPU Auto-Frequency (3 SM8250 EPSS clusters, 15 ms schedutil-style).
         * Elish PEP ships CpuPerformanceEnable=0 and there is no other CPU DVFS owner,
         * so leaving this disabled pins the A77 clusters near their minimum OPP. */
        ULONG retLen = 0u;
        if (NT_SUCCESS(ZwQuerySystemInformation(8u, curPerf, sizeof(curPerf), &retLen)) &&
            retLen >= sizeof(curPerf)) {
            if (havePrevPerf) {
                ULONG cBusy[3] = { 0u, 0u, 0u };
                for (ULONG c = 0u; c < 8u; c++) {
                    LONGLONG dIdle  = curPerf[c].IdleTime.QuadPart - prevPerf[c].IdleTime.QuadPart;
                    LONGLONG dTotal = (curPerf[c].KernelTime.QuadPart + curPerf[c].UserTime.QuadPart)
                                    - (prevPerf[c].KernelTime.QuadPart + prevPerf[c].UserTime.QuadPart);
                    ULONG pct = (dTotal > 0LL && dTotal > dIdle)
                              ? (ULONG)(((dTotal - dIdle) * 100LL) / dTotal) : 0u;
                    if (pct > 100u) pct = 100u;
                    ULONG cl = (c < 4u) ? 0u : ((c < 7u) ? 1u : 2u);
                    if (pct > cBusy[cl]) cBusy[cl] = pct;
                }
                for (ULONG d = 0u; d < 3u; d++) {
                    if (epss[d] == NULL) continue;
                    ULONG target;
                    if (cBusy[d] >= 50u) {
                        target = lutMax[d];
                    } else if (cBusy[d] >= 18u) {
                        target = (cBusy[d] * lutMax[d]) / 55u;
                        if (target > lutMax[d]) target = lutMax[d];
                        if (target < curCpuIdx[d]) {
                            ULONG step = (curCpuIdx[d] > 2u) ? (curCpuIdx[d] - 2u) : 0u;
                            if (target < step) target = step;
                        }
                    } else {
                        target = (curCpuIdx[d] > 2u) ? (curCpuIdx[d] - 2u) : 0u;
                    }
                    if (target != curCpuIdx[d]) {
                        W32(epss[d], 0x320u, target);
                        curCpuIdx[d] = target;
                    }
                }
            }
            RtlCopyMemory(prevPerf, curPerf, sizeof(prevPerf));
            havePrevPerf = TRUE;
        }

        /* Sample GPU on demand or every two ticks (~30 ms). */
        if ((wake == STATUS_WAIT_1 || (tick & 1u) == 0u) && g_HwReady &&
            !g_HwWedged && !g_CurrentFState && g_HfiVa != NULL) {
            LONGLONG nowQpc = KeQueryPerformanceCounter(NULL).QuadPart;
            ULONGLONG curBusy = HwReadGpuBusyCycles();
            LONGLONG dtUs = (qFreq.QuadPart > 0) ? (((nowQpc - prevGpuQpc) * 1000000LL) / qFreq.QuadPart) : 60000LL;
            prevGpuQpc = nowQpc;
            ULONGLONG dBusy = (curBusy >= prevGpuBusy) ? (curBusy - prevGpuBusy) : 0ULL;
            prevGpuBusy = curBusy;

            ULONG busyPct = 0u;
            if (dtUs > 1000LL) {
                /* 19.2 MHz XO clock -> 19.2 cycles per us */
                ULONGLONG maxCycles = ((ULONGLONG)dtUs * 192ULL) / 10ULL;
                if (maxCycles > 0ULL) {
                    busyPct = (ULONG)((dBusy * 100ULL) / maxCycles);
                    if (busyPct > 100u) busyPct = 100u;
                }
            }

            ULONG targetOpp = curGpuOpp;
            if (busyPct >= 65u) {
                gpuIdleTicks = 0u;
                targetOpp = (curGpuOpp + 2u <= maxGpuOpp) ? (curGpuOpp + 2u) : maxGpuOpp;
            } else if (busyPct >= 32u) {
                gpuIdleTicks = 0u;
                targetOpp = (curGpuOpp + 1u <= maxGpuOpp) ? (curGpuOpp + 1u) : maxGpuOpp;
            } else if (busyPct < 14u) {
                gpuIdleTicks++;
                if (gpuIdleTicks >= 5u && curGpuOpp > 1u) {
                    targetOpp = curGpuOpp - 1u;
                    gpuIdleTicks = 2u; /* smooth step down every 180 ms while idle */
                }
            } else {
                gpuIdleTicks = 0u;
            }
            /* Keep the GPU at the top stock OPP while the display scan-copy blit is active.
             * The 2D copy occupies only a few ms per frame, so the busy-cycle sampler
             * under-reports the load and lets the governor sit at 400-490 MHz. */
            {
                LONG64 boostUntil = InterlockedCompareExchange64(&g_ScBoostUntilQpc, 0, 0);
                if (boostUntil != 0 && nowQpc < boostUntil && targetOpp < 7u) {
                    targetOpp = 7u;
                }
            }
            /* Thermal and firmware ceilings always take precedence over boost. */
            ULONG gpuTemp = HwReadTsens();
            if (targetOpp > maxGpuOpp) targetOpp = maxGpuOpp;
            if (gpuTemp >= 920u && targetOpp > 3u) targetOpp = 3u;
            else if (gpuTemp >= 850u && targetOpp > 6u) targetOpp = 6u;
            ULONG targetBw = (targetOpp >= 4u) ? 1u : 0u;

            if (targetOpp != curGpuOpp || targetBw != curGpuBw ||
                (ULONGLONG)g_CurrentFreqHz != kGpuHz[targetOpp]) {
                KeWaitForSingleObject(&g_DcvsLock, Executive, KernelMode, FALSE, NULL);
                if (g_HwReady && !g_HwWedged && !g_HwLowPower && !g_CurrentFState && g_HfiVa != NULL) {
                    if (HwDcvsSendVoteLocked(targetOpp, targetBw, kGpuHz[targetOpp], "SM8250_DCVS")) {
                        curGpuOpp = targetOpp;
                        curGpuBw  = targetBw;
                        gpuVotes++;
                        if (gpuVotes <= 12u || (gpuVotes % 64u) == 0u) {
                            LogPrint("hw: SM8250 GPU DCVS busy=%u%% temp=%u.%uC -> opp=%u (%llu MHz bw=%u) votes=%u\n",
                                     busyPct, gpuTemp / 10u, gpuTemp % 10u, curGpuOpp,
                                     kGpuHz[curGpuOpp] / 1000000ULL, curGpuBw, gpuVotes);
                        }
                    } else if (targetOpp > 6u) {
                        maxGpuOpp = targetOpp - 1u;
                        LogPrint("hw: SM8250 GPU DCVS opp=%u rejected, clamping maxGpuOpp=%u (%llu MHz)\n",
                                 targetOpp, maxGpuOpp, kGpuHz[maxGpuOpp] / 1000000ULL);
                    }
                }
                KeReleaseMutex(&g_DcvsLock, FALSE);
            }
        }
    }

    for (ULONG d = 0u; d < 3u; d++) {
        UnmapIo(&epss[d], 0x1000u);
    }
    InterlockedExchange(&g_HwDcvsParked, 1);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID HwDcvsThreadStart(VOID)
{
    if (g_DcvsThread != NULL) {
        return;
    }
    if (!g_DcvsStopInit) {
        KeInitializeEvent(&g_DcvsStopEvent, NotificationEvent, FALSE);
        KeInitializeEvent(&g_DcvsWakeEvent, SynchronizationEvent, FALSE);
        g_DcvsStopInit = TRUE;
    }
    KeClearEvent(&g_DcvsStopEvent);
    HANDLE hThread = NULL;
    NTSTATUS st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, HwSm8250AutoFreqThread, NULL);
    if (NT_SUCCESS(st) && hThread != NULL) {
        ObReferenceObjectByHandle(hThread, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                    (PVOID *)&g_DcvsThread, NULL);
        ZwClose(hThread);
    }
}

static VOID HwDcvsThreadStop(VOID)
{
    if (g_DcvsThread != NULL) {
        if (g_DcvsStopInit) {
            KeSetEvent(&g_DcvsStopEvent, IO_NO_INCREMENT, FALSE);
        }
        KeWaitForSingleObject(g_DcvsThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(g_DcvsThread);
        g_DcvsThread = NULL;
    }
}

static BOOLEAN HwRestoreBaseIrqMaskSyncCb(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    if (!g_HwReady || g_HwWedged || g_Kgsl == NULL) {
        return TRUE;
    }
    ULONG wantMask = (InterlockedCompareExchange(&g_FenceIrqArmed, 0, 0) != 0)
                     ? A650_RBBM_INT_ACTIVE_MASK : A650_RBBM_INT_BASE_MASK;
    if ((KgslR32(0x0038u) & A650_RBBM_INT_CP_SW) == 0u) {
        KgslW32(0x0038u, wantMask);
        DsbSy();
    }
    return TRUE;
}

/* Quiesce the SM8250 DCVS/polling thread before the SoC enters S0ix DRIPS so no
 * register access races with PEP power-domain collapse (was a hard hang + watchdog reset). */
VOID HwEnterLowPower(VOID)
{
    LARGE_INTEGER d;
    ULONG i;
    InterlockedExchange(&g_HwLowPower, 1);
    if (g_DcvsStopInit) {
        KeSetEvent(&g_DcvsWakeEvent, IO_NO_INCREMENT, FALSE);
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    for (i = 0u; i < 200u; i++) {
        if (InterlockedCompareExchange(&g_HwDcvsParked, 1, 1) != 0) {
            break;
        }
        d.QuadPart = -10000LL; /* 1 ms */
        KeDelayExecutionThread(KernelMode, FALSE, &d);
    }
    LogPrint("hw: low-power park (parked=%ld waits=%u)\n",
             InterlockedCompareExchange(&g_HwDcvsParked, 0, 0), i);
}

VOID HwBoostGpuActive(VOID)
{
    LARGE_INTEGER freq;
    LONGLONG now, until, prev;
    if (InterlockedCompareExchange(&g_HwLowPower, 0, 0) != 0) return;
    now = KeQueryPerformanceCounter(&freq).QuadPart;
    if (freq.QuadPart <= 0) return;
    until = now + (freq.QuadPart / 1000LL) * 400LL;
    prev = InterlockedCompareExchange64(&g_ScBoostUntilQpc, 0, 0);
    while (until > prev) {
        LONG64 old = InterlockedCompareExchange64(&g_ScBoostUntilQpc, until, prev);
        if (old == prev) break;
        prev = old;
    }
}

/* Called from submit/flip/scan-copy hot paths: keep the GPU at OPP7 for at least 400 ms
 * after the latest activity and wake the governor only while it still sits below OPP7. */
VOID HwNoteGpuActivity(VOID)
{
    if (InterlockedCompareExchange(&g_HwLowPower, 0, 0) != 0) {
        return;
    }
    HwBoostGpuActive();
    if (InterlockedCompareExchange(&g_DcvsOppIdx, 0, 0) < 7) {
        if (g_DcvsStopInit) {
            KeSetEvent(&g_DcvsWakeEvent, IO_VIDEO_INCREMENT, FALSE);
        }
    }
}

BOOLEAN HwInLowPower(VOID)
{
    return (InterlockedCompareExchange(&g_HwLowPower, 0, 0) != 0) ? TRUE : FALSE;
}

VOID HwExitLowPower(VOID)
{
    InterlockedExchange(&g_HwLowPower, 0);
    if (g_DcvsStopInit) {
        KeSetEvent(&g_DcvsWakeEvent, IO_NO_INCREMENT, FALSE);
    }
    if (InterlockedCompareExchange(&g_TlbFlushPending, 0, 0) != 0) {
        Cb0TlbInvalidateAsid(0u);
    }
    LogPrint("hw: low-power unpark (tlbPending cleared)\n");
}

NTSTATUS HwSetPowerFState(UINT FState)
{
    /* SM8250 (Adreno 650): keep GMU at fixed F0 (587 MHz) across display blank/wake.
     * Sending DCVS_FSTATE(F2->F0) during Modern Standby triggers a TDR + CP_ME_INIT timeout
     * on wake, leaving the screen blank. */
    UNREFERENCED_PARAMETER(FState);
    InterlockedExchange(&g_CurrentFState, 0);
    return STATUS_SUCCESS;
}

#if 0
static NTSTATUS HwSetPowerFState_UNUSED(UINT FState)
{
    uint32_t gpuLvl = 9u, bwLvl = 9u;
    uint64_t freqHz = A650_MAX_FREQ_HZ;
    ULONG clamped = (FState > 2u) ? 2u : FState;
    BOOLEAN needResumeHw = (clamped == 0u);
    BOOLEAN transitioned = FALSE;

    A650IfpcFStateToOpp(clamped, &gpuLvl, &bwLvl, &freqHz);
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_SUCCESS;
    }

    /* Strict lock hierarchy: g_HwLock -> g_DcvsLock (only F0 resume touches GX/IRQ under g_HwLock) */
    if (needResumeHw) {
        KeWaitForSingleObject(&g_HwLock, Executive, KernelMode, FALSE, NULL);
    }
    KeWaitForSingleObject(&g_DcvsLock, Executive, KernelMode, FALSE, NULL);
    /* Match the boot vote when returning to F0. */
    gpuLvl = (clamped == 0u) ? 6u : 1u;
    bwLvl  = (clamped == 0u) ? 1u : 0u;
    freqHz = (clamped == 0u) ? 587000000ULL : 305000000ULL;
    if (g_HwReady && !g_HwWedged && g_HfiVa != NULL) {
        if (g_Sched.active_fstate != clamped) {
            if (HwDcvsSendVoteLocked(gpuLvl, bwLvl, freqHz, "DCVS_FSTATE")) {
                g_Sched.active_fstate = clamped;
                g_Sched.ifpc_transitions++;
                transitioned = TRUE;
                if (clamped == 2u) {
                    InterlockedIncrement(&g_SuspendCount);
                }
                if (clamped == 0u) {
                    LONGLONG nowQpc = KeQueryPerformanceCounter(NULL).QuadPart;
                    InterlockedExchange(&g_GpuInactive, 0);
                    g_DcvsLastQpc = nowQpc;
                    InterlockedExchange64(&g_LastSubmitQpc, nowQpc);
                    g_DcvsLastBusy = HwReadGpuBusyCycles();
                }
                InterlockedExchange(&g_CurrentFState, (LONG)clamped);
                if (g_Sched.ifpc_transitions <= 16u || (g_Sched.ifpc_transitions % 64u) == 0u) {
                    LogPrint("hw: PoFx F%u -> GMU DCVS(gpu=%u bw=%u freq=%lluMHz ifpc=%u count=%u)\n",
                             clamped, gpuLvl, bwLvl, freqHz / 1000000ULL,
                             g_IfpcEnabled ? 1u : 0u, g_Sched.ifpc_transitions);
                }
            }
        }
    } else {
        InterlockedExchange(&g_CurrentFState, (LONG)clamped);
        InterlockedExchange64(&g_CurrentFreqHz, (LONGLONG)freqHz);
    }
    KeReleaseMutex(&g_DcvsLock, FALSE);
    if (clamped == 0u && g_DcvsStopInit) {
        KeSetEvent(&g_DcvsWakeEvent, IO_VIDEO_INCREMENT, FALSE);
    }

    /* On S0ix resume (F2/F1 -> F0), ensure GX AHB fence is open and base RBBM IRQ mask is armed (DIRQL-synchronized) */
    if (needResumeHw) {
        if (transitioned && g_HwReady && !g_HwWedged && HwKeepaliveVote(TRUE)) {
            (void)GxAxiGateOpen();
            if (g_DxgkSyncValid && g_DxgkSync.DxgkCbSynchronizeExecution != NULL) {
                BOOLEAN syncRet = FALSE;
                NTSTATUS sst = g_DxgkSync.DxgkCbSynchronizeExecution(
                    g_DxgkSync.DeviceHandle, HwRestoreBaseIrqMaskSyncCb, NULL, 0u, &syncRet);
                if (!NT_SUCCESS(sst)) {
                    (void)HwRestoreBaseIrqMaskSyncCb(NULL);
                }
            } else {
                (void)HwRestoreBaseIrqMaskSyncCb(NULL);
            }
            (void)HwKeepaliveVote(FALSE);
        }
        KeReleaseMutex(&g_HwLock, FALSE);
    }
    return STATUS_SUCCESS;
}
#endif

UINT HwCurrentFState(VOID)
{
    return (UINT)InterlockedCompareExchange(&g_CurrentFState, 0, 0);
}

ULONGLONG HwCurrentFreqHz(VOID)
{
    LONGLONG hz = InterlockedCompareExchange64(&g_CurrentFreqHz, 0, 0);
    return (hz > 0) ? (ULONGLONG)hz : HwGpuMaxFreqHz();
}

BOOLEAN HwIfpcEnabled(VOID)
{
    return g_IfpcEnabled;
}

typedef struct _A650_FLUSH_CTX {
    ULONG   Ring;
    ULONG   OldWptr;
    ULONG   NewWptr;
    ULONG   Seq;
    BOOLEAN HasSmmu;
    BOOLEAN RestoredMask;
    BOOLEAN UnstuckIrq;
    ULONG   PrevMask;
    ULONG   StuckSt;
    ULONG   StuckMask;
    ULONG   StuckIrqs;
    ULONG   StuckIsrEntries;
    ULONG   StuckCpInt;
    ULONG   StuckRbbm;
    ULONG   StuckCurRing;
    ULONG   StuckPreemptCnt;
    ULONG   BeforeGicEn;
    ULONG   BeforeGicP;
    ULONG   BeforeGicA;
    ULONGLONG BeforeRouter;
} A650_FLUSH_CTX;

/* Exact mainline a6xx_flush() + a6xx_preempt_trigger() synchronized with HwIsr() at DIRQL */
static BOOLEAN HwSubmitFlushSyncCb(PVOID Context)
{
    A650_FLUSH_CTX *fc = (A650_FLUSH_CTX *)Context;
    ULONG r = fc->Ring;

    /* DIRQL-serialized RBBM_INT_0 health check (never races HwIsr on 0x0037/0x0038!).
     * Under on-demand one-shot fence IRQs, BIT(20) is intentionally masked when g_FenceIrqArmed==0;
     * require TWO consecutive 16-submit checks with unchanged g_IrqCount AND pending (st0 & mask)
     * before triggering HwHealGicSpiDirql() so a brand-new IRQ arriving right as we enter DIRQL
     * never causes a false-positive unstuck heal. */
    if ((fc->Seq & 15u) == 0u) {
        ULONG mask = KgslR32(0x0038u);
        ULONG curIrqs = (ULONG)InterlockedCompareExchange(&g_IrqCount, 0, 0);
        LONG armed = InterlockedCompareExchange(&g_FenceIrqArmed, 0, 0);
        if ((mask & A650_RBBM_INT_CP_SW) == 0u) {
            ULONG restore = armed ? A650_RBBM_INT_ACTIVE_MASK : A650_RBBM_INT_BASE_MASK;
            KgslW32(0x0038u, mask | restore);
            DsbSy();
            fc->RestoredMask = TRUE;
            fc->PrevMask = mask;
            g_IrqStuckPendingStreak = 0u;
        } else if (curIrqs == g_LastCheckedIrqCount) {
            ULONG st0 = KgslR32(0x0201u);
            if ((st0 & mask & (A650_RBBM_INT_FENCE_BITS | A650_RBBM_INT_CP_SW)) != 0u) {
                if (++g_IrqStuckPendingStreak >= 2u) {
                    g_IrqStuckPendingStreak = 0u;
                    fc->UnstuckIrq = TRUE;
                    fc->StuckSt = st0;
                    fc->StuckMask = mask;
                    fc->StuckIrqs = curIrqs;
                    fc->StuckIsrEntries = (ULONG)InterlockedCompareExchange(&g_IsrEntries, 0, 0);
                    fc->StuckCpInt = KgslR32(0x0823u);
                    fc->StuckRbbm = KgslR32(0x0210u);
                    fc->StuckCurRing = g_CurRing;
                    fc->StuckPreemptCnt = (ULONG)InterlockedCompareExchange(&g_PreemptCount, 0, 0);
                    HwReadGicSpiState(A650_GIC_INTID_GPU, &fc->BeforeGicEn, &fc->BeforeGicP, &fc->BeforeGicA);
                    HwReadGicSpiDetail(A650_GIC_INTID_GPU, NULL, NULL, NULL, NULL, &fc->BeforeRouter);
                    /* Drop physical SPI 300 wire strictly LOW before self-healing GIC-600 Distributor */
                    KgslW32(0x0038u, 0u);
                    KgslW32(0x0037u, 0xFFFFFFFFu);
                    DsbSy();
                    (void)KgslR32(0x0201u);
                    HwHealGicSpiDirql(A650_GIC_INTID_GPU);
                    KgslW32(0x0038u, A650_RBBM_INT_BASE_MASK);
                    DsbSy();
                    (void)KgslR32(0x0038u);
                    InterlockedExchange(&g_FenceIrqArmed, 0);
                }
            } else {
                g_IrqStuckPendingStreak = 0u;
            }
        } else {
            g_IrqStuckPendingStreak = 0u;
        }
        g_LastCheckedIrqCount = curIrqs;
    }

    g_RingWptr[r] = fc->NewWptr;
    InterlockedExchange((volatile LONG *)&g_RingSubmittedFence[r], (LONG)fc->Seq);
    /* Match mainline a6xx_flush(): NEVER overwrite g_PreemptRecVa[r]->wptr here while a
     * preemption save into rec[r] may be in flight; HwPreemptTriggerDirql() updates
     * rec[next]->wptr strictly when programming the incoming ring! */
    DmbSy();

    if (g_ActiveRings <= 1u) {
        HwFencedWriteDirql(0x0807u, fc->NewWptr, 1u);
        return TRUE;
    }
    HwPreemptReconcileDirql();
    LONG pState = InterlockedCompareExchange(&g_PreemptState, 0, 0);
    if (pState == A650_PREEMPT_NONE && g_CurRing == r && HwPickNextRingDirql() == r) {
        ULONG hwRptr = KgslR32(0x0806u) & KGSL_RING_MASK;
        ULONG hwWptr = KgslR32(0x0807u) & KGSL_RING_MASK;
        if (hwRptr == hwWptr) {
            /* Waking an idle ring at fc->OldWptr: arm progress guard so a higher-priority
             * submit arriving 1 us later cannot slam STOP=1 while BV/BR are at [OldWptr..OldWptr+1]
             * (CP_THREAD_CONTROL SYNC|BR) before CP_SET_PSEUDO_REG executes. */
            g_CurRingEntryRptr    = fc->OldWptr & KGSL_RING_MASK;
            g_CurRingEntryDone    = (g_MemptrsVa != NULL && r < A650_NR_RINGS)
                                    ? g_MemptrsVa[MEMPTRS_RING(r) + MEMPTRS_OFF_FENCE_BR] : 0u;
            g_CurRingEntryMinDw   = fc->HasSmmu ? A650_PREEMPT_MIN_DW_SMMU : A650_PREEMPT_MIN_DW_PLAIN;
            g_CurRingNeedProgress = TRUE;
        }
        HwFencedWriteDirql(0x0807u, fc->NewWptr, 1u);
        g_RingRestoreWptr[r] = FALSE;
    } else {
        /* Never push new user IB1 packets onto g_CurRing while STOP=1 is already armed
         * for another ring OR while a higher-priority ring is already runnable (keeping
         * g_CurRing's current YIELD terminal so BV cannot cross into the new submit). */
        g_RingRestoreWptr[r] = TRUE;
        HwPreemptTriggerDirql();
    }
    /* If another ring still has pending work (e.g. Ring 2 waiting behind active Ring 0),
     * arm one-shot BIT(20) CP_CACHE_FLUSH_TS at DIRQL so the active ring's completion
     * immediately triggers preemption to the waiting ring instead of starving! */
    if (HwAnyOtherRingPendingDirql()) {
        HwArmFenceIrqDirql();
    }
    return TRUE;
}

static BOOLEAN HwPreemptTriggerSyncCb(PVOID Context)
{
    (void)Context;
    HwPreemptTriggerDirql();
    return TRUE;
}

VOID HwTriggerPreempt(ULONG TargetRing)
{
    (void)TargetRing;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !g_HwReady || g_HwWedged || g_ActiveRings <= 1u) {
        return;
    }
    if (g_DxgkSyncValid && g_DxgkSync.DxgkCbSynchronizeExecution != NULL) {
        BOOLEAN syncRet = FALSE;
        (void)g_DxgkSync.DxgkCbSynchronizeExecution(
            g_DxgkSync.DeviceHandle, HwPreemptTriggerSyncCb, NULL, 0u, &syncRet);
    } else {
        HwPreemptTriggerDirql();
    }
}

NTSTATUS HwSubmitPrioEx(ULONG Prio, A650_AS *As, const ULONGLONG *IbIova, const ULONG *IbDwords,
                        const BOOLEAN *IbIsCtxRestore, ULONG Count, PULONG Fence, ULONG QueueTag,
                        A650_RING_WAIT *Space, A650_SUBMIT_TIMING *Timing)
{
    ULONG ring = (g_ActiveRings > 1u) ? A650SchedClampPrio(Prio) : 0u;
    uint32_t smmuPkt[A650_SMMU_SWITCH_MAX_DWORDS];
    uint32_t smmuDw = 0u;
    uint32_t pseudoPkt[24];
    uint32_t pseudoDw = 0u;
    A650_AS *targetAs = NULL;
    BOOLEAN sameCtx = FALSE;
    ULONG emitCount = 0u;
    ULONG need, wptr, seq, totalDwords = 0;
    ULONGLONG vaMemptrs = g_KernVaBase + A650_OFF_MEMPTRS;
    ULONGLONG vaFenceBr = vaMemptrs + (MEMPTRS_RING(ring) + MEMPTRS_OFF_FENCE_BR) * 4ULL;
    ULONGLONG vaFenceBv = vaMemptrs + (MEMPTRS_RING(ring) + MEMPTRS_OFF_FENCE_BV) * 4ULL;
    ULONGLONG vaTtbr0Mem = vaMemptrs + (MEMPTRS_RING(ring) + MEMPTRS_OFF_TTBR0_LO) * 4ULL;

    if (!g_HwReady || g_RingVa[ring] == NULL || g_Kgsl == NULL) return STATUS_DEVICE_NOT_READY;
    if (Count == 0 || Count > 512u) return STATUS_INVALID_PARAMETER;

    /* Auto-boost out of F1/F2 S0ix sleep back to active F0 OPP before executing 3D workload */
    if (InterlockedCompareExchange(&g_CurrentFState, 0, 0) != 0) {
        (void)HwSetPowerFState(0u);
    }
    HwDcvsOnSubmitFast();

    ULONGLONG lockStart = Timing ? A650Time100ns() : 0;
    KeWaitForSingleObject(&g_HwLock, Executive, KernelMode, FALSE, NULL);
    if (Timing) Timing->HwLock += A650Time100ns() - lockStart;
    if (!g_HwReady || g_HwWedged || (QueueTag && QueueTag != HwQueueTag(Prio))) {
        KeReleaseMutex(&g_HwLock, FALSE);
        return STATUS_DEVICE_HARDWARE_ERROR;
    }

    /* Capture any asynchronous RBBM error IRQ into adreno650_crash.log cleanly at PASSIVE_LEVEL */
    ULONG errSt = InterlockedExchange((volatile LONG *)&g_PendingErrStatus, 0);
    if (errSt != 0u) {
        if (HwKeepaliveVote(TRUE)) {
            HwDumpFaultStateLocked("rbbm_err_irq", errSt);
            (void)HwKeepaliveVote(FALSE);
        }
    }

    /* Mainline a7xx_submit() + a6xx_set_pagetable(): emit real CP_SMMU_TABLE_UPDATE (0x53)
     * whenever the submitting context uses a different TTBR0 / ASID / CtxSeqno on this ring,
     * OR on the first submit after/across a cross-ring preemption boundary so CB0_TTBR0 is
     * hardware-guaranteed to match targetAs before any user IB1 executes!
     * Also decide CTX_RESTORE_BUF skipping strictly under g_HwLock (matching Linux ring->cur_ctx_seqno)
     * so concurrent submits from two devices or a GPU recovery can NEVER skip CTX_RESTORE_BUF after
     * CP_RESET_CONTEXT_STATE(ALL) or hardware reset. */
    targetAs = (g_SplitPagetables && As != NULL && As->L1Pa != 0ULL) ? As : g_DefaultAs;
    ULONG curPreemptGen = (ULONG)InterlockedCompareExchange(&g_PreemptCount, 0, 0);
    BOOLEAN ringNeedsSmmu = (g_ActiveRings > 1u) &&
        (ring != g_CurRing ||
         InterlockedCompareExchange(&g_PreemptState, 0, 0) != A650_PREEMPT_NONE ||
         g_RingLastPreemptGen[ring] != curPreemptGen);
    if (g_SplitPagetables && targetAs != NULL &&
        (ringNeedsSmmu ||
         targetAs->L1Pa != g_RingTtbr0Pa[ring] ||
         targetAs->Asid != g_RingAsid[ring] ||
         targetAs->CtxSeqno != g_RingCtxSeqno[ring] ||
         (g_ActiveRings > 1u &&
          (ring != g_CurRing ||
           targetAs->L1Pa != g_ActiveTtbr0Pa ||
           targetAs->Asid != g_ActiveAsid ||
           InterlockedCompareExchange(&g_PreemptState, 0, 0) != A650_PREEMPT_NONE)))) {
        ULONG prevSeq = g_RingSubmittedFence[ring];
        smmuDw = A650EmitSmmuTableUpdate(smmuPkt, A650_SMMU_SWITCH_MAX_DWORDS,
                                         targetAs->L1Pa, targetAs->Asid, 0u,
                                         vaFenceBr, prevSeq,
                                         vaTtbr0Mem, targetAs->CtxSeqno);
    }
    sameCtx = (smmuDw == 0u && targetAs != NULL &&
               targetAs->CtxSeqno != 0u &&
               targetAs->CtxSeqno == g_RingCtxSeqno[ring]);
    for (ULONG i = 0u; i < Count; i++) {
        if (IbIsCtxRestore != NULL && IbIsCtxRestore[i] && sameCtx) {
            continue;
        }
        emitCount++;
    }
    if (emitCount == 0u) {
        ULONG doneF = g_RingSubmittedFence[ring];
        KeReleaseMutex(&g_HwLock, FALSE);
        *Fence = (doneF != 0u) ? doneF : HwCompletedFence();
        return STATUS_SUCCESS;
    }
    if (g_ActiveRings > 1u) {
        ULONGLONG recIova  = g_KernVaBase + A650_OFF_PREEMPT_REC_BASE + (ULONGLONG)ring * A650_PREEMPT_REC_STRIDE;
        ULONGLONG postIova = g_KernVaBase + A650_OFF_PREEMPT_POSTAMBLE;
        pseudoDw = A650EmitSetPseudoReg(pseudoPkt, 24u, recIova, postIova, g_PostambleLen);
    }

    need = 64u + smmuDw + pseudoDw + 4u * emitCount;
    if (need >= KGSL_RING_DWORDS) {
        KeReleaseMutex(&g_HwLock, FALSE);
        return STATUS_INVALID_PARAMETER;
    }

    wptr = g_RingWptr[ring];
    if (!HwKeepaliveVote(TRUE)) {
        LogPrint("hw: submit keepalive AHB fence timeout (ctrl=0x%x)\n",
                 g_Gmu ? GmuDwR32(0x23B10u) : 0u);
        g_HwWedged = TRUE;
        KeReleaseMutex(&g_HwLock, FALSE);
        return STATUS_IO_TIMEOUT;
    }
    ULONG rptr = (ring == g_CurRing)
               ? (KgslR32(0x0806u) & KGSL_RING_MASK)
               : (g_MemptrsVa[MEMPTRS_RING(ring) + MEMPTRS_OFF_RPTR] & KGSL_RING_MASK);
    if (((rptr - wptr - 1u) & KGSL_RING_MASK) < need) {
        /* Nothing published yet. Sleep outside BOTH submit locks, then
         * recompute context, preemption state, WPTR and dependencies. */
        int pressure = A650RingFull(Space, A650Time100ns(), g_RingSubmittedFence[ring],
                                    rptr, HwQueueTag(Prio));
        if (pressure == A650_RING_STALLED) g_HwWedged = TRUE;
        (void)HwKeepaliveVote(FALSE);
        KeReleaseMutex(&g_HwLock, FALSE);
        return pressure == A650_RING_RETRY ? STATUS_RETRY : STATUS_IO_TIMEOUT;
    }

    seq = g_NextFence++;
    if (g_NextFence == 0) g_NextFence = 1;
    /* Publish tagged fence->ring mapping BEFORE stamping targetAs->LastSubmitFence so any
     * concurrent HwIsFenceDone() waiter resolves the exact ring without wrap aliasing. */
    InterlockedExchange64(&g_FenceRingTab[seq & A650_FENCE_RING_MASK],
                          (LONG64)(((ULONGLONG)seq << 32) | ring));
    if (targetAs != NULL) {
        targetAs->LastRingFence[ring] = seq;
        targetAs->LastSubmitFence = seq;
        if (targetAs->Asid < A650_ASID_TABLE_SIZE) {
            InterlockedExchange(&g_AsidLastFence[targetAs->Asid], (LONG)seq);
        }
    }
    A650SchedOnSubmit(&g_Sched, ring, seq);
    volatile ULONG *rva = g_RingVa[ring];
    ULONG n = 0;
#define RW(v) do { rva[(wptr + n++) & KGSL_RING_MASK] = (ULONG)(v); } while (0)
    /* Exact mainline Linux a6xx_submit() for Adreno 650 (single thread, no A7xx CP_THREAD_CONTROL) */
    if (smmuDw > 0u) {
        for (uint32_t k = 0u; k < smmuDw; k++) {
            RW(smmuPkt[k]);
        }
        g_RingTtbr0Pa[ring] = targetAs->L1Pa;
        g_RingAsid[ring] = targetAs->Asid;
        g_RingCtxSeqno[ring] = targetAs->CtxSeqno;
        if (ring == g_CurRing && InterlockedCompareExchange(&g_PreemptState, 0, 0) == A650_PREEMPT_NONE) {
            g_RingLastPreemptGen[ring] = curPreemptGen;
        }
        g_ActiveTtbr0Pa = targetAs->L1Pa;
        g_ActiveAsid = targetAs->Asid;
    } else if (targetAs != NULL) {
        g_RingCtxSeqno[ring] = targetAs->CtxSeqno;
    }
    for (ULONG i = 0; i < Count; i++) {
        if (IbIsCtxRestore != NULL && IbIsCtxRestore[i] && sameCtx) {
            continue;
        }
        RW(Pm4Type7(0x3Fu, 3u));
        RW((ULONG)IbIova[i]);
        RW((ULONG)(IbIova[i] >> 32));
        RW(IbDwords[i]);
        totalDwords += IbDwords[i];
    }
    RW(Pm4Type4(0x0885u, 1u)); RW(seq);
    RW(Pm4Type7(0x46u, 1u)); RW(24u);         /* CCU_INVALIDATE_DEPTH */
    RW(Pm4Type7(0x46u, 1u)); RW(25u);         /* CCU_INVALIDATE_COLOR */
    RW(Pm4Type7(0x46u, 4u)); RW(0x80000004u); /* CACHE_FLUSH_TS | INT */
    RW((ULONG)vaFenceBr); RW((ULONG)(vaFenceBr >> 32)); RW(seq);
#undef RW

    A650_FLUSH_CTX fc;
    RtlZeroMemory(&fc, sizeof(fc));
    fc.Ring = ring;
    fc.OldWptr = wptr;
    fc.NewWptr = (wptr + n) & KGSL_RING_MASK;
    fc.Seq = seq;
    fc.HasSmmu = (smmuDw > 0u);

    DmbSy();

    if (g_DxgkSyncValid && g_DxgkSync.DxgkCbSynchronizeExecution != NULL) {
        BOOLEAN syncRet = FALSE;
        NTSTATUS sst = g_DxgkSync.DxgkCbSynchronizeExecution(
            g_DxgkSync.DeviceHandle, HwSubmitFlushSyncCb, &fc, 0u, &syncRet);
        if (!NT_SUCCESS(sst)) {
            (void)HwSubmitFlushSyncCb(&fc);
        }
    } else {
        (void)HwSubmitFlushSyncCb(&fc);
    }
    (void)HwKeepaliveVote(FALSE);
    InterlockedExchange(&g_LastSubmittedFence, (LONG)seq);
    HwRecordFenceSubmit(seq, (ULONG)(ULONG_PTR)PsGetCurrentProcessId(), totalDwords);
    *Fence = seq;
    BOOLEAN doLog = (seq <= 8u || (seq % 4096u) == 0u);
    ULONG logIrqs = doLog ? HwIrqCount() : 0u;
    ULONGLONG logBusy = doLog ? HwReadGpuBusyCycles() : 0ULL;
    UINT logFState = doLog ? HwCurrentFState() : 0u;
    ULONG logIntSt = doLog ? KgslR32(0x0201u) : 0u;
    USHORT logAsid = (targetAs != NULL) ? targetAs->Asid : g_ActiveAsid;
    static ULONG s_SwitchLog = 0;
    BOOLEAN logSwitch = (smmuDw > 0u && ++s_SwitchLog <= 16u);
    ULONGLONG logTtbr0 = targetAs ? targetAs->L1Pa : 0ULL;
    KeReleaseMutex(&g_HwLock, FALSE);

    if (fc.RestoredMask) {
        LogPrint("hw: restored RBBM_INT_0_MASK (was 0x%08x) at seq=%u\n", fc.PrevMask, seq);
    }
    if (fc.UnstuckIrq) {
        HwWakeFenceWaiters(FALSE);
        static ULONG s_UnstuckLogs = 0;
        if (++s_UnstuckLogs <= 16u || (s_UnstuckLogs % 64u) == 0u) {
            ULONG gEn = 0, gP = 0, gA = 0, mEn = 0, mP = 0, mA = 0;
            ULONG gCtlr = 0, gGrp = 0, gPrio = 0, gCfg = 0;
            ULONGLONG gRouter = 0ULL;
            HwReadGicSpiState(A650_GIC_INTID_GPU, &gEn, &gP, &gA);
            HwReadGicSpiState(A650_GIC_INTID_MDSS, &mEn, &mP, &mA);
            HwReadGicSpiDetail(A650_GIC_INTID_GPU, &gCtlr, &gGrp, &gPrio, &gCfg, &gRouter);
            LogPrint("hw: unstuck RBBM_INT_0 (st=0x%08x mask=0x%08x irqs=%u isr=%u arms=%ld heals=%ld gic300=%u/%u/%u->%u/%u/%u ctlr=0x%x grp=%u prio=0x%02x cfg=%u router=0x%llx->0x%llx gic83=%u/%u/%u cpInt=0x%x rbbm=0x%x curR=%u pre=%u cnt=%u) at seq=%u\n",
                     fc.StuckSt, fc.StuckMask, fc.StuckIrqs, fc.StuckIsrEntries,
                     InterlockedCompareExchange(&g_FenceIrqArmCount, 0, 0),
                     InterlockedCompareExchange(&g_GicGpuHealCount, 0, 0),
                     fc.BeforeGicEn, fc.BeforeGicP, fc.BeforeGicA,
                     gEn, gP, gA, gCtlr, gGrp, gPrio, gCfg, fc.BeforeRouter, gRouter,
                     mEn, mP, mA,
                     fc.StuckCpInt, fc.StuckRbbm, fc.StuckCurRing, fc.StuckPreemptCnt, s_UnstuckLogs, seq);
        }
    }
    if (logSwitch) {
        LogPrint("hw: CP_SMMU_TABLE_UPDATE emitted (asid=%u ttbr0=0x%llx dw=%u seq=%u)\n",
                 (ULONG)logAsid, logTtbr0, smmuDw, seq);
    }
    if (doLog) {
#if ELISH_PORT
        LogPrint("hw: fence poll signals=%ld\n", g_PollSignals);
#endif
        ULONG gEn = 0, gP = 0, gA = 0;
        HwReadGicSpiState(A650_GIC_INTID_GPU, &gEn, &gP, &gA);
        LogPrint("hw: submit seq=%u ring=%u asid=%u hwIrqs=%u arms=%ld preempts=%ld stopFix=%ld bvDefer=%ld gicHeals=%ld gic300=%u/%u/%u intSt=0x%x busyCycles=%llu fstate=F%u\n",
                 seq, ring, (ULONG)logAsid, logIrqs,
                 InterlockedCompareExchange(&g_FenceIrqArmCount, 0, 0),
                 InterlockedCompareExchange(&g_PreemptCount, 0, 0),
                 InterlockedCompareExchange(&g_PreemptStopFixups, 0, 0),
                 InterlockedCompareExchange(&g_PreemptBvDeferCount, 0, 0),
                 InterlockedCompareExchange(&g_GicGpuHealCount, 0, 0),
                 gEn, gP, gA, logIntSt, logBusy, logFState);
    }
    return STATUS_SUCCESS;
}

NTSTATUS HwSubmitPrio(ULONG Prio, const ULONGLONG *IbIova, const ULONG *IbDwords, ULONG Count, PULONG Fence)
{
    A650_RING_WAIT space = {0};
    for (;;) {
        NTSTATUS st = HwSubmitPrioEx(Prio, g_DefaultAs, IbIova, IbDwords, NULL, Count, Fence, 0u, &space, NULL);
        if (st != STATUS_RETRY) return st;
        SleepMs(1u);
    }
}

NTSTATUS HwSubmit(const ULONGLONG *IbIova, const ULONG *IbDwords, ULONG Count, PULONG Fence)
{
    return HwSubmitPrio(2u, IbIova, IbDwords, Count, Fence);
}

/* Fine-grained per-AS VA & SMMU page-table operations (take ONLY As->Lock, never g_HwLock!) */
ULONGLONG HwAsVaAlloc(A650_AS *As, SIZE_T Size)
{
    ULONGLONG va;
    A650_AS *target = (As != NULL) ? As : g_DefaultAs;
    if (target == NULL) return 0ULL;
    KeWaitForSingleObject(&target->Lock, Executive, KernelMode, FALSE, NULL);
    va = AsVaAllocLocked(target, Size);
    KeReleaseMutex(&target->Lock, FALSE);
    return va;
}

BOOLEAN HwAsVaReserve(A650_AS *As, ULONGLONG Va, SIZE_T Size)
{
    BOOLEAN ok;
    A650_AS *target = (As != NULL) ? As : g_DefaultAs;
    if (target == NULL) return FALSE;
    KeWaitForSingleObject(&target->Lock, Executive, KernelMode, FALSE, NULL);
    ok = AsVaReserveLocked(target, Va, Size);
    KeReleaseMutex(&target->Lock, FALSE);
    return ok;
}

VOID HwAsVaFree(A650_AS *As, ULONGLONG Va, SIZE_T Size)
{
    A650_AS *target = (As != NULL) ? As : g_DefaultAs;
    if (target == NULL) return;
    KeWaitForSingleObject(&target->Lock, Executive, KernelMode, FALSE, NULL);
    AsVaFreeLocked(target, Va, Size);
    KeReleaseMutex(&target->Lock, FALSE);
}

NTSTATUS HwAsMapMdl(A650_AS *As, ULONGLONG Va, PMDL Mdl, SIZE_T Size, BOOLEAN ReadOnly, BOOLEAN Coherent)
{
    BOOLEAN ok;
    ULONGLONG attr;
    A650_AS *target = (As != NULL) ? As : g_DefaultAs;
    if (target == NULL || Mdl == NULL || Size == 0) return STATUS_INVALID_PARAMETER;
    if (Coherent) {
        attr = ReadOnly ? K_ATTR_GPU_RO_WB : K_ATTR_GPU_RW_WB;
    } else {
        attr = ReadOnly ? K_ATTR_GPU_RO : K_ATTR_GPU_RW;
    }
    KeWaitForSingleObject(&target->Lock, Executive, KernelMode, FALSE, NULL);
    ok = AsMapRangeLocked(target, Va, MmGetMdlPfnArray(Mdl), 0ULL, Size / PAGE_SIZE, attr);
    KeReleaseMutex(&target->Lock, FALSE);
    return ok ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

BOOLEAN HwPrrSupported(VOID)
{
    return (g_PrrPagePa != 0ULL) ? TRUE : FALSE;
}

BOOLEAN HwPrrHwActive(VOID)
{
    return g_PrrHwActive;
}

NTSTATUS HwAsMapMdlSubrangeNoFlush(A650_AS *As, ULONGLONG Va, PMDL Mdl, SIZE_T SrcOffsetBytes,
                                   SIZE_T Size, BOOLEAN ReadOnly, BOOLEAN Coherent, PBOOLEAN OutNeedFlush)
{
    BOOLEAN ok;
    ULONGLONG attr;
    A650_AS *target = (As != NULL) ? As : g_DefaultAs;
    SIZE_T mdlBytes;
    const PFN_NUMBER *pfns;

    if (target == NULL || Mdl == NULL || Size == 0 ||
        (Va & (PAGE_SIZE - 1u)) != 0 || (SrcOffsetBytes & (PAGE_SIZE - 1u)) != 0 ||
        (Size & (PAGE_SIZE - 1u)) != 0) {
        return STATUS_INVALID_PARAMETER;
    }
    mdlBytes = MmGetMdlByteCount(Mdl);
    if (SrcOffsetBytes > mdlBytes || Size > mdlBytes - SrcOffsetBytes) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Va < A650_VA_USER_START || Va > HwUserVaEnd() || Size > HwUserVaEnd() - Va) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Coherent) {
        attr = ReadOnly ? K_ATTR_GPU_RO_WB : K_ATTR_GPU_RW_WB;
    } else {
        attr = ReadOnly ? K_ATTR_GPU_RO : K_ATTR_GPU_RW;
    }
    pfns = MmGetMdlPfnArray(Mdl);
    KeWaitForSingleObject(&target->Lock, Executive, KernelMode, FALSE, NULL);
    ok = AsMapRangeLockedEx(target, Va, pfns + (SrcOffsetBytes >> PAGE_SHIFT), 0ULL,
                            Size >> PAGE_SHIFT, attr, FALSE, OutNeedFlush);
    KeReleaseMutex(&target->Lock, FALSE);
    return ok ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

NTSTATUS HwAsMapMdlSubrange(A650_AS *As, ULONGLONG Va, PMDL Mdl, SIZE_T SrcOffsetBytes,
                            SIZE_T Size, BOOLEAN ReadOnly, BOOLEAN Coherent)
{
    BOOLEAN needFlush = FALSE;
    NTSTATUS st = HwAsMapMdlSubrangeNoFlush(As, Va, Mdl, SrcOffsetBytes, Size, ReadOnly, Coherent, &needFlush);
    if (NT_SUCCESS(st) && needFlush) {
        HwAsFlushTlb(As);
    }
    return st;
}

NTSTATUS HwAsMapNullNoFlush(A650_AS *As, ULONGLONG Va, SIZE_T Size, PBOOLEAN OutNeedFlush)
{
    BOOLEAN ok;
    ULONGLONG attr;
    A650_AS *target = (As != NULL) ? As : g_DefaultAs;

    if (target == NULL || Size == 0 || g_PrrPagePa == 0ULL ||
        (Va & (PAGE_SIZE - 1u)) != 0 || (Size & (PAGE_SIZE - 1u)) != 0) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Va < A650_VA_USER_START || Va > HwUserVaEnd() || Size > HwUserVaEnd() - Va) {
        return STATUS_INVALID_PARAMETER;
    }
    /* When hardware SMMU PRR is active (CB_ACTLR.PRR=1 & PRR_CFG=g_PrrPagePa), map RW so
     * GPU sparse writes silently drop without permission faults while reads return 0 and
     * .rck instructions report non-resident; if PRR HW were inactive, map RO to protect the zero page. */
    attr = g_PrrHwActive ? K_ATTR_GPU_RW_WB : K_ATTR_GPU_RO_WB;
    KeWaitForSingleObject(&target->Lock, Executive, KernelMode, FALSE, NULL);
    ok = AsMapRepeatPageLockedEx(target, Va, g_PrrPagePa, Size >> PAGE_SHIFT, attr, FALSE, OutNeedFlush);
    KeReleaseMutex(&target->Lock, FALSE);
    return ok ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

NTSTATUS HwAsMapNull(A650_AS *As, ULONGLONG Va, SIZE_T Size)
{
    BOOLEAN needFlush = FALSE;
    NTSTATUS st = HwAsMapNullNoFlush(As, Va, Size, &needFlush);
    if (NT_SUCCESS(st) && needFlush) {
        HwAsFlushTlb(As);
    }
    return st;
}

BOOLEAN HwAsUnmapNoFlush(A650_AS *As, ULONGLONG Va, SIZE_T Size)
{
    BOOLEAN unmapped = FALSE;
    A650_AS *target = (As != NULL) ? As : g_DefaultAs;
    if (target == NULL || Va == 0ULL || Size == 0) return FALSE;
    KeWaitForSingleObject(&target->Lock, Executive, KernelMode, FALSE, NULL);
    unmapped = AsUnmapRangeLocked(target, Va, Size / PAGE_SIZE, FALSE);
    KeReleaseMutex(&target->Lock, FALSE);
    return unmapped;
}

VOID HwAsFlushTlb(A650_AS *As)
{
    A650_AS *target = (As != NULL) ? As : g_DefaultAs;
    if (target == NULL) return;
    Cb0TlbInvalidateAsid(target->Asid);
}

VOID HwAsUnmap(A650_AS *As, ULONGLONG Va, SIZE_T Size)
{
    A650_AS *target = (As != NULL) ? As : g_DefaultAs;
    if (target == NULL || Va == 0ULL || Size == 0) return;
    KeWaitForSingleObject(&target->Lock, Executive, KernelMode, FALSE, NULL);
    (void)AsUnmapRangeLocked(target, Va, Size / PAGE_SIZE, TRUE);
    KeReleaseMutex(&target->Lock, FALSE);
}

ULONGLONG VaAlloc(SIZE_T Size)                  { return HwAsVaAlloc(g_DefaultAs, Size); }
BOOLEAN   VaReserve(ULONGLONG Va, SIZE_T Size)  { return HwAsVaReserve(g_DefaultAs, Va, Size); }
VOID      VaFree(ULONGLONG Va, SIZE_T Size)     { HwAsVaFree(g_DefaultAs, Va, Size); }
NTSTATUS  MmuMap(ULONGLONG Va, PMDL Mdl, SIZE_T Size, BOOLEAN ReadOnly)
{
    return HwAsMapMdl(g_DefaultAs, Va, Mdl, Size, ReadOnly, TRUE);
}
VOID MmuUnmap(ULONGLONG Va, SIZE_T Size)        { HwAsUnmap(g_DefaultAs, Va, Size); }

/* Lock-free physical page allocators (called OUTSIDE g_BoLock and g_HwLock for fine-grained locking!) */
PMDL TgAllocPhysicalMdl(SIZE_T Size)
{
    PHYSICAL_ADDRESS lo, hi, skip;
    PMDL mdl;
    PPFN_NUMBER pfns;
    SIZE_T pages = Size / PAGE_SIZE;

    /* MUST pass LowAddress == 0 so ntoskrnl MiAllocatePagesForMdl takes its O(1) free/zero-list
     * pop path (~1-3 ms for 24 MiB) instead of linearly scanning/trimming the PFN database
     * (which caused 35-880 ms freezes per texture allocation when LowAddress == 4 GiB).
     * MDSS SMMU Stage-1 uses scattered 4KB pages, so <4 GiB no longer needs to be reserved. */
    lo.QuadPart = 0;
    hi.QuadPart = A650_SMMU_PA_LIMIT;
    skip.QuadPart = 0;
    mdl = MmAllocatePagesForMdlEx(lo, hi, skip, Size, MmCached, MM_ALLOCATE_FULLY_REQUIRED);
    if (mdl == NULL) return NULL;

    pfns = MmGetMdlPfnArray(mdl);
    for (SIZE_T i = 0; i < pages; i++) {
        if ((ULONGLONG)pfns[i] >= (1ULL << 24)) {
            MmFreePagesFromMdl(mdl);
            ExFreePool(mdl);
            return NULL;
        }
    }
    return mdl;
}

PMDL TgAllocScatteredWcMdl(SIZE_T Size)
{
    PHYSICAL_ADDRESS lo, hi, skip;
    PMDL mdl;
    PPFN_NUMBER pfns;
    SIZE_T pages = Size / PAGE_SIZE;

    if (Size == 0 || (Size & (PAGE_SIZE - 1u)) != 0 || Size > (64ULL * 1024ULL * 1024ULL)) {
        return NULL;
    }
    /* Allocate scattered 4KB MmWriteCombined pages anywhere in 36-bit RAM with LowAddress == 0
     * so ntoskrnl uses the fast page-list path (ZERO <4 GiB contiguous requirement under MDSS Stage-1). */
    lo.QuadPart = 0;
    hi.QuadPart = A650_SMMU_PA_LIMIT;
    skip.QuadPart = 0;
    mdl = MmAllocatePagesForMdlEx(lo, hi, skip, Size, MmWriteCombined, MM_ALLOCATE_FULLY_REQUIRED);
    if (mdl == NULL) return NULL;
    pfns = MmGetMdlPfnArray(mdl);
    for (SIZE_T i = 0; i < pages; i++) {
        if ((ULONGLONG)pfns[i] >= (1ULL << 24)) {
            MmFreePagesFromMdl(mdl);
            ExFreePool(mdl);
            return NULL;
        }
    }
    return mdl;
}

VOID TgFreePhysicalMdl(PMDL Mdl, PVOID KernelVa)
{
    if (Mdl == NULL) return;
    if (KernelVa != NULL) MmUnmapLockedPages(KernelVa, Mdl);
    MmFreePagesFromMdl(Mdl);
    ExFreePool(Mdl);
}

VOID TgContigPoolCleanup(VOID)
{
    /* No static contiguous pool needed when MDSS SMMU Stage-1 scatter IOVA is active (0 bytes overhead!) */
}

PMDL TgAllocContiguousMdl(SIZE_T Size, PVOID *KernelVa)
{
    PHYSICAL_ADDRESS lo, hi, bound;
    PVOID kva = NULL;
    PMDL mdl;
    PPFN_NUMBER pfns;

    if (Size == 0 || (Size & (PAGE_SIZE - 1u)) != 0 || Size > (64ULL * 1024ULL * 1024ULL)) {
        return NULL;
    }
    lo.QuadPart = 0x80000000LL;
    hi.QuadPart = 0xFFFFFFFFLL;
    bound.QuadPart = 0;
    kva = MmAllocateContiguousMemorySpecifyCache(Size, lo, hi, bound, MmWriteCombined);
    if (kva == NULL) return NULL;
    mdl = IoAllocateMdl(kva, (ULONG)Size, FALSE, FALSE, NULL);
    if (mdl == NULL) {
        MmFreeContiguousMemorySpecifyCache(kva, Size, MmWriteCombined);
        return NULL;
    }
    MmBuildMdlForNonPagedPool(mdl);
    pfns = MmGetMdlPfnArray(mdl);
    if (pfns == NULL || (((ULONGLONG)pfns[0] << PAGE_SHIFT) + Size) > 0x100000000ULL) {
        IoFreeMdl(mdl);
        MmFreeContiguousMemorySpecifyCache(kva, Size, MmWriteCombined);
        return NULL;
    }
    RtlZeroMemory(kva, Size);
    if (KernelVa != NULL) *KernelVa = kva;
    return mdl;
}

VOID TgFreeContiguousMdl(PMDL Mdl, PVOID KernelVa, SIZE_T Size)
{
    if (Mdl != NULL) IoFreeMdl(Mdl);
    if (KernelVa != NULL) {
        MmFreeContiguousMemorySpecifyCache(KernelVa, Size, MmWriteCombined);
    }
}

PMDL TgAllocPages(SIZE_T Size, ULONG Flags, PULONGLONG Iova, PVOID *KernelVa)
{
    PMDL mdl = TgAllocPhysicalMdl(Size);
    ULONGLONG va;
    if (mdl == NULL) return NULL;
    va = HwAsVaAlloc(g_DefaultAs, Size);
    if (va == 0ULL || !NT_SUCCESS(HwAsMapMdl(g_DefaultAs, va, mdl, Size, (Flags & MSM_BO_GPU_READONLY) != 0, TRUE))) {
        if (va != 0ULL) HwAsVaFree(g_DefaultAs, va, Size);
        TgFreePhysicalMdl(mdl, NULL);
        return NULL;
    }
    *Iova = va;
    *KernelVa = NULL;
    return mdl;
}

VOID TgFreePages(PMDL Mdl, PVOID KernelVa, SIZE_T Size, ULONGLONG Iova)
{
    if (Mdl == NULL) return;
    if (Iova != 0ULL) {
        HwAsUnmap(g_DefaultAs, Iova, Size);
        HwAsVaFree(g_DefaultAs, Iova, Size);
    }
    TgFreePhysicalMdl(Mdl, KernelVa);
}

PMDL TgAllocContiguousPages(SIZE_T Size, ULONG Flags, PULONGLONG Iova, PVOID *KernelVa)
{
    PVOID kva = NULL;
    PMDL mdl = TgAllocContiguousMdl(Size, &kva);
    ULONGLONG va;
    if (mdl == NULL) return NULL;
    va = HwAsVaAlloc(g_DefaultAs, Size);
    if (va == 0ULL || !NT_SUCCESS(HwAsMapMdl(g_DefaultAs, va, mdl, Size, (Flags & MSM_BO_GPU_READONLY) != 0, FALSE))) {
        if (va != 0ULL) HwAsVaFree(g_DefaultAs, va, Size);
        TgFreeContiguousMdl(mdl, kva, Size);
        return NULL;
    }
    *Iova = va;
    *KernelVa = kva;
    return mdl;
}

VOID TgFreeContiguousPages(PMDL Mdl, PVOID KernelVa, SIZE_T Size, ULONGLONG Iova)
{
    if (Mdl == NULL) return;
    if (Iova != 0ULL) {
        HwAsUnmap(g_DefaultAs, Iova, Size);
        HwAsVaFree(g_DefaultAs, Iova, Size);
    }
    TgFreeContiguousMdl(Mdl, KernelVa, Size);
}

/* ---- elish: GPU screen copy (DWM primary -> firmware framebuffer) ----------
 * The CPU copy takes 9.5-12 ms per 1800x2880 frame, longer than a 120 Hz
 * refresh. The 2D engine does it in a few ms. Linear to linear, 8888.
 * Firmware pitch (7200) is not 64-byte aligned, so even and odd rows are
 * written by separate blits with a doubled pitch; odd rows use a base rounded
 * down to 64 bytes plus an x offset. Bands keep both row sets close together
 * so the panel never sees a half-updated area. */
#define SCANCOPY_SLOTS      4u
#define SCANCOPY_MAX_BYTES  (32ULL * 1024ULL * 1024ULL)
#define SCANCOPY_BAND       256u
typedef struct {
    ULONGLONG   Iova;       /* VA reservation, SCANCOPY_MAX_BYTES */
    SIZE_T      Pages;      /* pages currently mapped, 0 = none */
    PFN_NUMBER *Pfns;
    ULONG       Stamp;
    BOOLEAN     Coherent;
} SCANCOPY_SLOT;
static SCANCOPY_SLOT g_ScSlot[SCANCOPY_SLOTS];
static PFN_NUMBER   *g_ScTmpPfns;
static PMDL          g_ScIbMdl;
static PVOID         g_ScIbKva;
static ULONGLONG     g_ScIbIova;
static ULONGLONG     g_ScDstIova;
static ULONGLONG     g_ScDstPa;
static SIZE_T        g_ScDstBytes;
static ULONG         g_ScStamp;
static ULONG         g_ScSeq;
static KMUTEX        g_ScLock;
static volatile LONG g_ScLockInit;

static VOID ScanCopyForget(VOID)   /* default AS is being destroyed: page tables go with it */
{
    ULONG i;
    if (InterlockedCompareExchange(&g_ScLockInit, 2, 2) != 2) return;
    KeWaitForSingleObject(&g_ScLock, Executive, KernelMode, FALSE, NULL);
    if (g_ScIbMdl != NULL) {
        TgFreeContiguousMdl(g_ScIbMdl, g_ScIbKva, PAGE_SIZE);
        g_ScIbMdl = NULL; g_ScIbKva = NULL; g_ScIbIova = 0ULL;
    }
    for (i = 0u; i < SCANCOPY_SLOTS; i++) {
        g_ScSlot[i].Iova = 0ULL;
        g_ScSlot[i].Pages = 0;
    }
    g_ScDstIova = 0ULL; g_ScDstPa = 0ULL; g_ScDstBytes = 0;
    KeReleaseMutex(&g_ScLock, FALSE);
}

static volatile LONG g_ScWhy;
static ULONGLONG ScanCopyMapSrcLocked(const UCHAR *Va, SIZE_T Bytes, BOOLEAN Coherent)
{
    const UCHAR *base = (const UCHAR *)((ULONG_PTR)Va & ~((ULONG_PTR)PAGE_SIZE - 1u));
    SIZE_T pages = ((SIZE_T)(Va - base) + Bytes + PAGE_SIZE - 1u) >> PAGE_SHIFT;
    SIZE_T p;
    ULONG i, victim = 0u;
    SCANCOPY_SLOT *s;
    ULONGLONG attr = Coherent ? K_ATTR_GPU_RO_WB : K_ATTR_GPU_RO;

    if (pages == 0 || pages > (SCANCOPY_MAX_BYTES >> PAGE_SHIFT)) { InterlockedExchange(&g_ScWhy, 1); return 0ULL; }
    for (p = 0; p < pages; p++) {
        PHYSICAL_ADDRESS pa = MmGetPhysicalAddress((PVOID)(base + (p << PAGE_SHIFT)));
        if (pa.QuadPart == 0) { InterlockedExchange(&g_ScWhy, 2 + (LONG)(p & 0xFFFFu)); return 0ULL; }
        g_ScTmpPfns[p] = (PFN_NUMBER)((ULONGLONG)pa.QuadPart >> PAGE_SHIFT);
    }
    for (i = 0u; i < SCANCOPY_SLOTS; i++) {
        s = &g_ScSlot[i];
        if (s->Pages == pages && s->Coherent == Coherent &&
            RtlCompareMemory(s->Pfns, g_ScTmpPfns, pages * sizeof(PFN_NUMBER)) == pages * sizeof(PFN_NUMBER)) {
            s->Stamp = ++g_ScStamp;
            return s->Iova + (ULONGLONG)(Va - base);
        }
        if (g_ScSlot[i].Pages == 0 || (g_ScSlot[victim].Pages != 0 && g_ScSlot[i].Stamp < g_ScSlot[victim].Stamp)) {
            victim = i;
        }
    }
    s = &g_ScSlot[victim];
    if (s->Iova == 0ULL) {
        s->Iova = HwAsVaAlloc(g_DefaultAs, SCANCOPY_MAX_BYTES);
        if (s->Iova == 0ULL) { InterlockedExchange(&g_ScWhy, 0x20001); return 0ULL; }
    }
    if (s->Pages != 0) {
        HwAsUnmap(g_DefaultAs, s->Iova, s->Pages << PAGE_SHIFT);
        s->Pages = 0;
    }
    KeWaitForSingleObject(&g_DefaultAs->Lock, Executive, KernelMode, FALSE, NULL);
    if (!AsMapRangeLocked(g_DefaultAs, s->Iova, g_ScTmpPfns, 0ULL, pages, attr)) {
        InterlockedExchange(&g_ScWhy, 0x20002 + (LONG)(pages & 0xFFFFu));
        KeReleaseMutex(&g_DefaultAs->Lock, FALSE);
        return 0ULL;
    }
    KeReleaseMutex(&g_DefaultAs->Lock, FALSE);
    RtlCopyMemory(s->Pfns, g_ScTmpPfns, pages * sizeof(PFN_NUMBER));
    s->Pages = pages;
    s->Coherent = Coherent;
    s->Stamp = ++g_ScStamp;
    return s->Iova + (ULONGLONG)(Va - base);
}

static BOOLEAN ScanCopyInitLocked(ULONGLONG DstPa, SIZE_T DstBytes)
{
    ULONG i;
    SIZE_T maxPages = (SIZE_T)(SCANCOPY_MAX_BYTES >> PAGE_SHIFT);
    if (g_ScTmpPfns == NULL) {
        g_ScTmpPfns = (PFN_NUMBER *)ExAllocatePool2(POOL_FLAG_NON_PAGED, maxPages * sizeof(PFN_NUMBER), A650_POOL_TAG);
        if (g_ScTmpPfns == NULL) { InterlockedExchange(&g_ScWhy, 0x10001); return FALSE; }
    }
    for (i = 0u; i < SCANCOPY_SLOTS; i++) {
        if (g_ScSlot[i].Pfns == NULL) {
            g_ScSlot[i].Pfns = (PFN_NUMBER *)ExAllocatePool2(POOL_FLAG_NON_PAGED, maxPages * sizeof(PFN_NUMBER), A650_POOL_TAG);
            if (g_ScSlot[i].Pfns == NULL) { InterlockedExchange(&g_ScWhy, 0x10002); return FALSE; }
        }
    }
    if (g_ScIbMdl == NULL) {
        g_ScIbMdl = TgAllocContiguousPages(PAGE_SIZE, 0u, &g_ScIbIova, &g_ScIbKva);
        if (g_ScIbMdl == NULL) { InterlockedExchange(&g_ScWhy, 0x10003); return FALSE; }
    }
    if (g_ScDstIova == 0ULL || g_ScDstPa != DstPa || g_ScDstBytes != DstBytes) {
        ULONGLONG va;
        SIZE_T pages = (DstBytes + PAGE_SIZE - 1u) >> PAGE_SHIFT;
        BOOLEAN ok;
        if (g_ScDstIova != 0ULL || (DstPa & (PAGE_SIZE - 1u)) != 0u) { InterlockedExchange(&g_ScWhy, 0x10004); return FALSE; }
        va = HwAsVaAlloc(g_DefaultAs, pages << PAGE_SHIFT);
        if (va == 0ULL) { InterlockedExchange(&g_ScWhy, 0x10005); return FALSE; }
        KeWaitForSingleObject(&g_DefaultAs->Lock, Executive, KernelMode, FALSE, NULL);
        ok = AsMapRangeLocked(g_DefaultAs, va, NULL, DstPa, pages, K_ATTR_GPU_RW);
        KeReleaseMutex(&g_DefaultAs->Lock, FALSE);
        if (!ok) { InterlockedExchange(&g_ScWhy, 0x10006); return FALSE; }
        g_ScDstIova = va; g_ScDstPa = DstPa; g_ScDstBytes = DstBytes;
    }
    return TRUE;
}

static volatile LONG g_ScFailLogs;
static VOID ScanCopyFailLog(const char *Why, ULONG A, ULONG B)
{
    LONG n = InterlockedIncrement(&g_ScFailLogs);
    if (n <= 12 || (n % 240) == 0) {
        LogPrint("hw: scan copy unavailable (%s a=%u b=%u why=0x%x) #%ld ready=%u wedged=%u irql=%u\n",
                 Why, A, B, (ULONG)InterlockedCompareExchange(&g_ScWhy, 0, 0),
                 n, g_HwReady ? 1u : 0u, g_HwWedged ? 1u : 0u, (ULONG)KeGetCurrentIrql());
    }
}

static ULONG g_ScMapUsSum, g_ScBlitUsSum, g_ScCount;

/* TRUE = the whole frame is in the framebuffer. FALSE = caller must CPU-copy.
 * *Failed is set only when the GPU accepted the work and did not finish it. */
BOOLEAN HwScanCopy(const UCHAR *SrcVa, ULONG SrcPitch, BOOLEAN SrcCoherent, ULONGLONG DstPa, ULONG DstPitch,
                   SIZE_T DstBytes, ULONG Width, ULONG Height, BOOLEAN SwapRB, PBOOLEAN Failed)
{
    ULONGLONG src, flushIova, ibIova;
    ULONG *ib;
    ULONG n = 0u, y0, p, shift, dwords, fence = 0u;
    const ULONG fmt = 48u;                               /* FMT6_8_8_8_8_UNORM */
    const ULONG cntl = (fmt << 8) | (0xFu << 20);        /* R2D_UNORM8, all channels */
    LARGE_INTEGER freq = { 0 }, tMap0, tMap1, tDone;

    *Failed = FALSE;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !g_HwReady || g_HwWedged || g_DefaultAs == NULL) {
        ScanCopyFailLog("state", (ULONG)KeGetCurrentIrql(), (ULONG)g_HwReady);
        return FALSE;
    }
    if (SrcVa == NULL || Width == 0u || Height == 0u || Width > 4096u || Height > 4096u ||
        ((ULONG_PTR)SrcVa & 63u) != 0u || (SrcPitch & 63u) != 0u || (DstPitch & 31u) != 0u ||
        SrcPitch < Width * 4u || DstPitch < Width * 4u || (SIZE_T)DstPitch * Height > DstBytes) {
        ScanCopyFailLog("args", SrcPitch, DstPitch);
        return FALSE;
    }
    if (InterlockedCompareExchange(&g_ScLockInit, 1, 0) == 0) {
        KeInitializeMutex(&g_ScLock, 0);
        InterlockedExchange(&g_ScLockInit, 2);
    }
    if (InterlockedCompareExchange(&g_ScLockInit, 2, 2) != 2) {
        ScanCopyFailLog("lockinit", 0u, 0u);
        return FALSE;
    }

    KeWaitForSingleObject(&g_ScLock, Executive, KernelMode, FALSE, NULL);
    tMap0 = KeQueryPerformanceCounter(&freq);
    if (!ScanCopyInitLocked(DstPa, DstBytes)) {
        ScanCopyFailLog("init", (ULONG)DstPa, (ULONG)DstBytes);
        KeReleaseMutex(&g_ScLock, FALSE);
        return FALSE;
    }
    if ((src = ScanCopyMapSrcLocked(SrcVa, (SIZE_T)SrcPitch * (Height - 1u) + (SIZE_T)Width * 4u, SrcCoherent)) == 0ULL) {
        ScanCopyFailLog("mapsrc", (ULONG)(ULONG_PTR)SrcVa, SrcPitch);
        KeReleaseMutex(&g_ScLock, FALSE);
        return FALSE;
    }
    tMap1 = KeQueryPerformanceCounter(NULL);
    ib = (ULONG *)g_ScIbKva;
    ibIova = g_ScIbIova;
    flushIova = g_ScIbIova + PAGE_SIZE - 64u;
    shift = (DstPitch & 63u) / 4u;                       /* 7200 -> 8 pixels */

    ib[n++] = Pm4Type7(0x65u, 1u); ib[n++] = 12u;        /* CP_SET_MARKER RM6_BLIT2DSCALE */
    ib[n++] = Pm4Type7(0x43u, 3u); ib[n++] = 0x00040000u; ib[n++] = 0u; ib[n++] = 0u; /* draw states off */
    ib[n++] = Pm4Type7(0x46u, 1u); ib[n++] = 25u;        /* PC_CCU_INVALIDATE_COLOR */
    ib[n++] = Pm4Type7(0x46u, 1u); ib[n++] = 24u;        /* PC_CCU_INVALIDATE_DEPTH */
    ib[n++] = Pm4Type7(0x46u, 1u); ib[n++] = 49u;        /* CACHE_INVALIDATE (UCHE) */
    ib[n++] = Pm4Type7(0x26u, 0u);                       /* CP_WAIT_FOR_IDLE */
    ib[n++] = Pm4Type4(0x8C00u, 2u); ib[n++] = cntl; ib[n++] = 0u;   /* RB_A2D_BLT_CNTL, PIXEL_CNTL */
    ib[n++] = Pm4Type4(0x8400u, 1u); ib[n++] = cntl;                 /* GRAS_A2D_BLT_CNTL */
    ib[n++] = Pm4Type4(0xACC0u, 1u); ib[n++] = (fmt << 3) | (0xFu << 12); /* SP_A2D_OUTPUT_INFO */

    if ((DstPitch & 63u) == 0u) {
        /* Elish GOP pitch 6400 is 64-byte aligned: no even/odd row split is needed, so one
         * A2D blit covers a whole band. Halves the command count (10 vs 20 blits). */
        for (y0 = 0u; y0 < Height; y0 += SCANCOPY_BAND) {
            ULONG band = min(SCANCOPY_BAND, Height - y0);
            ULONGLONG s = src + (ULONGLONG)y0 * SrcPitch;
            ULONGLONG d = g_ScDstIova + (ULONGLONG)y0 * DstPitch;
            if (n + 32u > (PAGE_SIZE - 128u) / 4u) break;
            ib[n++] = Pm4Type4(0xB4C0u, 5u);             /* TPL1_A2D_SRC_TEXTURE_* */
            ib[n++] = fmt | (1u << 20) | (1u << 22);
            ib[n++] = Width | (band << 15);
            ib[n++] = (ULONG)s; ib[n++] = (ULONG)(s >> 32);
            ib[n++] = SrcPitch << 3;
            ib[n++] = Pm4Type4(0x8C17u, 4u);             /* RB_A2D_DEST_BUFFER_* */
            ib[n++] = fmt | (SwapRB ? (1u << 10) : 0u);
            ib[n++] = (ULONG)d; ib[n++] = (ULONG)(d >> 32);
            ib[n++] = DstPitch >> 6;
            ib[n++] = Pm4Type4(0x8401u, 4u);             /* GRAS_A2D_SRC_XMIN..YMAX, .8 fixed */
            ib[n++] = 0u; ib[n++] = (Width - 1u) << 8; ib[n++] = 0u; ib[n++] = (band - 1u) << 8;
            ib[n++] = Pm4Type4(0x8405u, 2u);             /* GRAS_A2D_DEST_TL, BR */
            ib[n++] = 0u; ib[n++] = (Width - 1u) | ((band - 1u) << 16);
            ib[n++] = Pm4Type7(0x2Cu, 1u); ib[n++] = 3u; /* CP_BLIT BLIT_OP_SCALE */
        }
    } else {
        for (y0 = 0u; y0 < Height; y0 += SCANCOPY_BAND) {
            ULONG band = min(SCANCOPY_BAND, Height - y0);
            for (p = 0u; p < 2u; p++) {
                ULONG rows = (band + 1u - p) / 2u;
                ULONG x = p * shift;
                ULONGLONG s = src + (ULONGLONG)(y0 + p) * SrcPitch;
                ULONGLONG d = g_ScDstIova + (ULONGLONG)y0 * DstPitch + (ULONGLONG)((p * DstPitch) & ~63u);
                if (rows == 0u || n + 32u > (PAGE_SIZE - 128u) / 4u) continue;
                ib[n++] = Pm4Type4(0xB4C0u, 5u);         /* TPL1_A2D_SRC_TEXTURE_* */
                ib[n++] = fmt | (1u << 20) | (1u << 22);
                ib[n++] = Width | (rows << 15);
                ib[n++] = (ULONG)s; ib[n++] = (ULONG)(s >> 32);
                ib[n++] = ((SrcPitch * 2u) >> 6) << 9;
                ib[n++] = Pm4Type4(0x8C17u, 4u);         /* RB_A2D_DEST_BUFFER_* */
                ib[n++] = fmt | (SwapRB ? (1u << 10) : 0u);  /* WXYZ swaps R and B */
                ib[n++] = (ULONG)d; ib[n++] = (ULONG)(d >> 32);
                ib[n++] = (DstPitch * 2u) >> 6;
                ib[n++] = Pm4Type4(0x8401u, 4u);         /* GRAS_A2D_SRC_XMIN..YMAX, .8 fixed */
                ib[n++] = 0u; ib[n++] = (Width - 1u) << 8; ib[n++] = 0u; ib[n++] = (rows - 1u) << 8;
                ib[n++] = Pm4Type4(0x8405u, 2u);         /* GRAS_A2D_DEST_TL, BR */
                ib[n++] = x; ib[n++] = (x + Width - 1u) | ((rows - 1u) << 16);
                ib[n++] = Pm4Type7(0x2Cu, 1u); ib[n++] = 3u; /* CP_BLIT BLIT_OP_SCALE */
            }
        }
    }
    ib[n++] = Pm4Type7(0x46u, 4u); ib[n++] = 29u;        /* PC_CCU_FLUSH_COLOR_TS */
    ib[n++] = (ULONG)flushIova; ib[n++] = (ULONG)(flushIova >> 32); ib[n++] = ++g_ScSeq;
    ib[n++] = Pm4Type7(0x26u, 0u);
    DsbSy();

    dwords = n;
    if (!NT_SUCCESS(HwSubmitPrio(0u, &ibIova, &dwords, 1u, &fence))) {
        KeReleaseMutex(&g_ScLock, FALSE);
        return FALSE;
    }
    if (!HwWaitFenceEx(fence, 100u, FALSE)) {
        *Failed = TRUE;
        LogPrint("hw: scan copy did not complete (fence=%u)\n", fence);
        KeReleaseMutex(&g_ScLock, FALSE);
        return FALSE;
    }
    tDone = KeQueryPerformanceCounter(NULL);
    if (freq.QuadPart > 0) {
        ULONG mapUs = (ULONG)(((tMap1.QuadPart - tMap0.QuadPart) * 1000000LL) / freq.QuadPart);
        ULONG blitUs = (ULONG)(((tDone.QuadPart - tMap1.QuadPart) * 1000000LL) / freq.QuadPart);
        g_ScMapUsSum += mapUs;
        g_ScBlitUsSum += blitUs;
        g_ScCount++;
        if (g_ScCount == 1u || (g_ScCount % 300u) == 0u) {
            LogPrint("hw: scan copy #%u map=%u us blit+wait=%u us avg map=%u us blit=%u us ib_dw=%u\n",
                     g_ScCount, mapUs, blitUs, g_ScMapUsSum / g_ScCount,
                     g_ScBlitUsSum / g_ScCount, dwords);
        }
        /* Keep the GPU at the top stock OPP (670 MHz) while frames are being copied. */
        HwNoteGpuActivity();
    }
    KeReleaseMutex(&g_ScLock, FALSE);
    return TRUE;
}

ULONG HwReadTsens(VOID)
{
    /* Poll TSENS2 sensor 1 (gpuss-0) or sensor 5 (gpuss-4) */
    if (g_Tsens2 == NULL) return 0;

    /* We only mapped TM (0x0C273000), skip reading SROT (0x0C224000) CTRL to avoid faults.
     * TSENS is definitely initialized and enabled by XBL/Linux. */

    for (ULONG i = 0; i < 25; i++) {
        /* SM8250 TSENS0 (0x0C263000) sensor 15 = gpuss-0-usr */
        ULONG status = R32(g_Tsens2, 0x0A0u + 15u * 4u);
        if (status != 0xFFFFFFFFU && (status & (1u << 21))) {
            LONG raw = (LONG)(status & 0xFFFu);
            if (raw & 0x800) raw |= ~0xFFF;
            return (ULONG)raw; /* return in deciCelsius */
        }
        StallUs(100u);
    }
    return 0;
}
