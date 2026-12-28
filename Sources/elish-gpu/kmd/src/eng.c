/*
 * eng.c - Async WDDM 2.4 Paging, Blt/Fill & 120 Hz Scanout Worker Engine (Adreno 650 KMD)
 * Genuine hardware fence synchronization (zero artificial busy-sleep hacks).
 */
#include "adreno650.h"
#include "eng_blt_fast.h"
#include "eng_blt_rotate.h"

typedef struct _ENG_ITEM {
    LIST_ENTRY    Link;
    LARGE_INTEGER SubmitQpc;
    ULONG         NodeOrdinal;
    ULONG         Fence;
    ULONG         HwFence;
    ULONG         OwnerPid;
    ULONG         Bytes;
    ULONG         Prio;
    BOOLEAN       IsPaging;
    BOOLEAN       IsPreempt;
    BOOLEAN       IsStatic;
    BOOLEAN       IsCritical;
    UCHAR         Cmds[1];
} ENG_ITEM;

static LIST_ENTRY       g_NodeQueues[A650_NUM_NODES];
static ULONG            g_NodeHighPrioCount[A650_NUM_NODES];
static KSPIN_LOCK       g_QueueLock;
static KEVENT           g_Kick;
static KEVENT           g_Stop;
static KEVENT           g_PerfWake;
static KEVENT           g_PerfTimerEvent;
static PEX_TIMER        g_PerfTimer = NULL;
static PKTHREAD         g_Thread = NULL;

#define ENG_BLT_HELPERS 3u
typedef struct _ENG_BLT_JOB {
    PUCHAR       DstBase;
    const UCHAR *SrcBase;
    ULONG        DstPitch;
    ULONG        SrcPitch;
    ULONG        TotalBands;
    LONGLONG     Left;
    LONGLONG     Dx;
    LONGLONG     Dy;
    LONGLONG     Width;
    LONGLONG     Top;
    LONGLONG     Bottom;
    BOOLEAN      SwapRb;
    BOOLEAN      ForceOpaque;
} ENG_BLT_JOB;
static KEVENT           g_BltStop;
static KEVENT           g_BltKick[ENG_BLT_HELPERS];
static KEVENT           g_BltDone[ENG_BLT_HELPERS];
static PKTHREAD         g_BltWorkers[ENG_BLT_HELPERS];
static ULONG            g_BltWorkerCount = 0u;
static ENG_BLT_JOB      g_BltJob;

static EXT_CALLBACK EngPerfTimerCb;
static VOID EngPerfTimerCb(PEX_TIMER Timer, PVOID Context)
{
    UNREFERENCED_PARAMETER(Timer);
    UNREFERENCED_PARAMETER(Context);
    KeSetEvent(&g_PerfTimerEvent, IO_NO_INCREMENT, FALSE);
}
static A650_FENCE_DONE  g_Done = NULL;
static PVOID            g_DoneCtx = NULL;
static volatile LONG    g_ScanKick = 0;
static volatile LONG    g_FStatePending = -1;
static volatile LONG    g_AbortStall = 0;
static volatile LONG    g_QueueDepth = 0;
static volatile LONG    g_RealWorkPending = 0;
static volatile LONG    g_ExecTraceCount = 0;
static LONGLONG         g_PerfLastDoneQpc = 0LL;
static ENG_ITEM         g_PreemptSlots[8];
static ENG_ITEM         g_RenderSlots[32];

static ENG_ITEM *DequeueHighestPrioLocked(VOID)
{
    ULONG bestNode = A650_NUM_NODES;
    ULONG bestPrio = 0xFFFFFFFFu;

    /* Schedule across WDDM nodes by priority while strictly preserving FIFO
     * submission order WITHIN each NodeOrdinal. WDDM dxgmms2 requires
     * SubmissionFenceId completions on a given node to be strictly monotonic;
     * executing a high-priority Flip/ContextSwitch packet ahead of an earlier
     * 3D packet on the same node causes BugCheck 0x119 (1, INVALID_FENCE_ID).
     * Priority inheritance boosts a node whose queue contains any Prio==0 or
     * Preempt item so its FIFO head drains ahead of lower-priority nodes. */
    for (ULONG n = 0; n < A650_NUM_NODES; n++) {
        if (IsListEmpty(&g_NodeQueues[n])) {
            continue;
        }
        ENG_ITEM *head = CONTAINING_RECORD(g_NodeQueues[n].Flink, ENG_ITEM, Link);
        ULONG effPrio;
        if (head->IsPreempt) {
            effPrio = 0u;
        } else if (g_NodeHighPrioCount[n] > 0u) {
            effPrio = 1u;
        } else {
            effPrio = head->Prio + 2u;
        }
        if (effPrio < bestPrio) {
            bestPrio = effPrio;
            bestNode = n;
        }
    }
    if (bestNode >= A650_NUM_NODES) {
        return NULL;
    }
    ENG_ITEM *it = CONTAINING_RECORD(RemoveHeadList(&g_NodeQueues[bestNode]), ENG_ITEM, Link);
    if ((it->IsPreempt || it->Prio == 0u) && g_NodeHighPrioCount[bestNode] > 0u) {
        g_NodeHighPrioCount[bestNode]--;
    }
    return it;
}

static BOOLEAN AllQueuesEmptyLocked(VOID)
{
    for (ULONG n = 0; n < A650_NUM_NODES; n++) {
        if (!IsListEmpty(&g_NodeQueues[n])) {
            return FALSE;
        }
    }
    return TRUE;
}

static VOID PurgeNodeNonPreemptLocked(ULONG Node, PLIST_ENTRY ToFree)
{
    PLIST_ENTRY cur = g_NodeQueues[Node].Flink;
    while (cur != &g_NodeQueues[Node]) {
        PLIST_ENTRY next = cur->Flink;
        ENG_ITEM *q = CONTAINING_RECORD(cur, ENG_ITEM, Link);
        if (!q->IsPreempt) {
            RemoveEntryList(cur);
            InterlockedDecrement(&g_QueueDepth);
            if (q->IsPaging || q->Bytes != 0u || q->Prio == 0u) {
                if (InterlockedDecrement(&g_RealWorkPending) < 0) {
                    InterlockedExchange(&g_RealWorkPending, 0);
                }
            }
            if (q->Prio == 0u && g_NodeHighPrioCount[Node] > 0u) {
                g_NodeHighPrioCount[Node]--;
            }
            if (q->IsStatic) {
                q->IsStatic = FALSE;
            } else {
                InsertTailList(ToFree, &q->Link);
            }
        }
        cur = next;
    }
}

static VOID FreePurgedList(PLIST_ENTRY ToFree)
{
    while (!IsListEmpty(ToFree)) {
        ENG_ITEM *q = CONTAINING_RECORD(RemoveHeadList(ToFree), ENG_ITEM, Link);
        ExFreePoolWithTag(q, A650_POOL_TAG);
    }
}

static PUCHAR View(A650_ALLOCATION *Al, ULONG Seg, ULONGLONG Addr, PMDL *Tmp)
{
    PUCHAR p = AllocPixels(Al);

    *Tmp = NULL;
    if (p == NULL && Al != NULL && Seg == 1u) {
        p = (PUCHAR)GartMapVa(Addr, Al->Size, Tmp);
    }
    return p;
}

/* DXGK PTEs can describe non-coherent system-memory pages. CPU BLT reads must
 * synchronize a device-written source before touching its MmCached alias. Keep
 * the policy identical to the DPU/GOP scan-copy path in disp.c. */
typedef struct _A650_BLT_SOURCE_SYNC {
    PMDL Mdl;
    ULONG MappingPath; /* 0=temporary GART view, 1=BO, 2=aperture, 3=PT view */
    BOOLEAN CacheStateKnown;
    BOOLEAN CacheCoherent;
    BOOLEAN FlushRequired;
    BOOLEAN FlushAttempted;
    BOOLEAN Flushed;
    KIRQL Irql;
} A650_BLT_SOURCE_SYNC;

static BOOLEAN A650BltSyncSourceForCpuRead(A650_ALLOCATION *Al, PMDL ViewMdl,
                                            A650_BLT_SOURCE_SYNC *State)
{
    if (Al == NULL || State == NULL) {
        return FALSE;
    }
    RtlZeroMemory(State, sizeof(*State));

    if (ViewMdl != NULL) {
        State->Mdl = ViewMdl;
        State->MappingPath = 0u;
        State->CacheStateKnown = FALSE;
        State->CacheCoherent = FALSE;
    } else if (Al->Bo != NULL) {
        State->Mdl = Al->Bo->Mdl;
        State->MappingPath = 1u;
        /* A GEM BO is device-visible memory; conservatively require DMA sync. */
        State->CacheStateKnown = TRUE;
        State->CacheCoherent = FALSE;
    } else if (Al->ApVa != NULL) {
        State->Mdl = Al->ApMdl;
        State->MappingPath = 2u;
        State->CacheStateKnown = FALSE;
        State->CacheCoherent = FALSE;
    } else {
        State->Mdl = Al->PtMdl;
        State->MappingPath = 3u;
        State->CacheStateKnown = Al->PtCacheStateKnown;
        State->CacheCoherent = Al->PtCacheCoherent;
    }

    State->FlushRequired = (BOOLEAN)(!State->CacheStateKnown || !State->CacheCoherent);
    State->Irql = KeGetCurrentIrql();
    if (!State->FlushRequired) {
        KeMemoryBarrier();
        return TRUE;
    }
    if (State->Mdl == NULL || State->Irql > DISPATCH_LEVEL) {
        return FALSE;
    }

    State->FlushAttempted = TRUE;
    /* TRUE means the device produced the bytes and the CPU is about to read them.
     * DmaOperation=TRUE covers the Adreno/SMMU bus-master access. */
    KeFlushIoBuffers(State->Mdl, TRUE, TRUE);
    __dsb(_ARM64_BARRIER_SY);
    KeMemoryBarrier();
    State->Flushed = TRUE;
    return TRUE;
}

static BOOLEAN IsRgba32Format(ULONG Fmt)
{
    return (BOOLEAN)(Fmt == D3DDDIFMT_A8B8G8R8 || Fmt == D3DDDIFMT_X8B8G8R8);
}

static BOOLEAN IsBgra32Format(ULONG Fmt)
{
    return (BOOLEAN)(Fmt == 0u || Fmt == D3DDDIFMT_A8R8G8B8 || Fmt == D3DDDIFMT_X8R8G8B8);
}

static VOID EngBltCopyBand(const ENG_BLT_JOB *Job, LONGLONG Y0, LONGLONG Y1)
{
    for (LONGLONG y = Y0; y < Y1; y++) {
        PUCHAR dstRow = Job->DstBase + (SIZE_T)y * Job->DstPitch + (SIZE_T)Job->Left * 4u;
        const UCHAR *srcRow = Job->SrcBase + (SIZE_T)(y + Job->Dy) * Job->SrcPitch + (SIZE_T)(Job->Left + Job->Dx) * 4u;
        a650_blt_row_fast((uint32_t *)dstRow, (const uint32_t *)srcRow,
                          Job->Width, Job->SwapRb ? 1 : 0, Job->ForceOpaque ? 1 : 0);
    }
}

static KSTART_ROUTINE EngBltWorkerThread;
static VOID EngBltWorkerThread(PVOID Ctx)
{
    ULONG idx = (ULONG)(ULONG_PTR)Ctx;
    PVOID objs[2] = { &g_BltKick[idx], &g_BltStop };
    NTSTATUS st;

    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    if (KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS) >= 8u) {
        KeSetSystemAffinityThreadEx((KAFFINITY)0xF8u); /* SM8550 Gold (A715/A710) + Prime (X3) */
    }
    for (;;) {
        st = KeWaitForMultipleObjects(2u, objs, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
        if (st == STATUS_WAIT_1) {
            break;
        }
        int64_t y0 = 0, y1 = 0;
        a650_blt_band_range(g_BltJob.Top, g_BltJob.Bottom, idx + 1u, g_BltJob.TotalBands, &y0, &y1);
        EngBltCopyBand(&g_BltJob, (LONGLONG)y0, (LONGLONG)y1);
        KeSetEvent(&g_BltDone[idx], IO_VIDEO_INCREMENT, FALSE);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

typedef struct _A650_BLT_SAMPLE {
    ULONG Nz16;
    ULONG Pixel00;
    ULONG PixelCenter;
    ULONG PixelLast;
    ULONGLONG Hash16;
    /* Spatial 16x16 sample mask: bit X in row Y is set for nonzero pixels. */
    ULONG MaskRows[16];
} A650_BLT_SAMPLE;

static PUCHAR g_BltRotateScratch = NULL;
static SIZE_T g_BltRotateScratchBytes = 0u;
static ULONG g_BltRotateTile[32][32];
static UCHAR g_BltRotateValid[32][32];
static ULONG g_BltRotateRow[32];
static UCHAR g_BltRotateRowValid[32];
static volatile LONG g_BltDiagCount = 0;

static BOOLEAN A650BltGetSurfaceLimits(const A650_ALLOCATION *Al,
                                       PULONG Width, PULONG Height)
{
    SIZE_T sizeHeight;
    ULONG pitchWidth;
    if (Al == NULL || Width == NULL || Height == NULL ||
        Al->Desc.pitch < 4u || (Al->Desc.pitch & 3u) != 0u ||
        Al->Desc.width == 0u || Al->Desc.height == 0u) {
        return FALSE;
    }
    pitchWidth = Al->Desc.pitch / 4u;
    sizeHeight = Al->Size / Al->Desc.pitch;
    *Width = (Al->Desc.width < pitchWidth) ? Al->Desc.width : pitchWidth;
    *Height = (Al->Desc.height < sizeHeight) ? Al->Desc.height :
              (sizeHeight > MAXULONG ? MAXULONG : (ULONG)sizeHeight);
    return (BOOLEAN)(*Width != 0u && *Height != 0u);
}

static VOID A650BltSampleRect(const PUCHAR Pixels, ULONG Width, ULONG Height,
                              ULONG Pitch, const A650_BLT_RECT64 *Region,
                              A650_BLT_SAMPLE *Sample)
{
    A650_BLT_RECT64 bounds, clipped;
    ULONG yi, xi;
    ULONGLONG hash = 14695981039346656037ULL;
    RtlZeroMemory(Sample, sizeof(*Sample));
    if (Pixels == NULL || Width == 0u || Height == 0u ||
        Pitch < 4u || (Pitch & 3u) != 0u ||
        (SIZE_T)Height > ((SIZE_T)-1) / Pitch ||
        (SIZE_T)Width > (SIZE_T)Pitch / 4u || Region == NULL) {
        return;
    }
    bounds.left = 0;
    bounds.top = 0;
    bounds.right = Width;
    bounds.bottom = Height;
    if (!a650_blt_rect_intersect(Region, &bounds, &clipped)) {
        return;
    }
    for (yi = 0u; yi < 16u; yi++) {
        ULONG y = (ULONG)(clipped.top +
            (((ULONGLONG)yi * (ULONGLONG)(clipped.bottom - clipped.top - 1)) / 15u));
        for (xi = 0u; xi < 16u; xi++) {
            ULONG x = (ULONG)(clipped.left +
                (((ULONGLONG)xi * (ULONGLONG)(clipped.right - clipped.left - 1)) / 15u));
            ULONG pixel = 0u;
            RtlCopyMemory(&pixel, Pixels + (SIZE_T)y * Pitch + (SIZE_T)x * 4u, sizeof(pixel));
            if (pixel != 0u) {
                Sample->Nz16++;
                Sample->MaskRows[yi] |= (1u << xi);
            }
            if (yi == 0u && xi == 0u) Sample->Pixel00 = pixel;
            if (yi == 8u && xi == 8u) Sample->PixelCenter = pixel;
            if (yi == 15u && xi == 15u) Sample->PixelLast = pixel;
            for (ULONG b = 0u; b < 4u; b++) {
                hash ^= (UCHAR)(pixel >> (b * 8u));
                hash *= 1099511628211ULL;
            }
        }
    }
    Sample->Hash16 = hash;
}

static VOID A650BltSampleSurface(const PUCHAR Pixels, ULONG Width, ULONG Height,
                                 ULONG Pitch, A650_BLT_SAMPLE *Sample)
{
    A650_BLT_RECT64 full;
    full.left = 0;
    full.top = 0;
    full.right = Width;
    full.bottom = Height;
    A650BltSampleRect(Pixels, Width, Height, Pitch, &full, Sample);
}

/* Emit a compact spatial mask so sparse/partial source content can be
 * distinguished from a coordinate transform that writes to the wrong area. */
static VOID A650BltLogSampleMask(LONG DiagNo, const char *Surface,
                                 const A650_BLT_SAMPLE *Sample)
{
    if (Surface == NULL || Sample == NULL) return;
    LogPrint("ELISH_BLT_MASK #%ld surface=%s nz=%lu rows=%04lx,%04lx,%04lx,%04lx,%04lx,%04lx,%04lx,%04lx,%04lx,%04lx,%04lx,%04lx,%04lx,%04lx,%04lx,%04lx\n",
             DiagNo, Surface, Sample->Nz16,
             (ULONG)Sample->MaskRows[0],  (ULONG)Sample->MaskRows[1],
             (ULONG)Sample->MaskRows[2],  (ULONG)Sample->MaskRows[3],
             (ULONG)Sample->MaskRows[4],  (ULONG)Sample->MaskRows[5],
             (ULONG)Sample->MaskRows[6],  (ULONG)Sample->MaskRows[7],
             (ULONG)Sample->MaskRows[8],  (ULONG)Sample->MaskRows[9],
             (ULONG)Sample->MaskRows[10], (ULONG)Sample->MaskRows[11],
             (ULONG)Sample->MaskRows[12], (ULONG)Sample->MaskRows[13],
             (ULONG)Sample->MaskRows[14], (ULONG)Sample->MaskRows[15]);
}

static A650_BLT_RECT64 A650BltRect64FromRect(const RECT *R)
{
    A650_BLT_RECT64 r;
    r.left = R->left;
    r.top = R->top;
    r.right = R->right;
    r.bottom = R->bottom;
    return r;
}

static VOID A650BltWriteValidRow(PUCHAR Dst, ULONG DstPitch,
                                 ULONG DstMaxW, ULONG DstMaxH,
                                 ULONG PhysicalY, ULONG StartX, ULONG Count,
                                 const ULONG *Pixels, const UCHAR *Valid,
                                 PULONGLONG WrittenPixels)
{
    ULONG x = 0u;
    /* Keep a final physical-address guard here even though the caller has
     * clipped the logical rectangle and validated the allocation layout. */
    if (Dst == NULL || Pixels == NULL || Valid == NULL || WrittenPixels == NULL ||
        DstPitch < 4u || (DstPitch & 3u) != 0u ||
        DstMaxW > DstPitch / 4u || PhysicalY >= DstMaxH ||
        StartX > DstMaxW || Count > DstMaxW - StartX) {
        return;
    }
    while (x < Count) {
        ULONG first;
        while (x < Count && !Valid[x]) x++;
        if (x >= Count) break;
        first = x;
        while (x < Count && Valid[x]) x++;
        RtlCopyMemory(Dst + (SIZE_T)PhysicalY * DstPitch + (SIZE_T)(StartX + first) * 4u,
                      Pixels + first, (SIZE_T)(x - first) * sizeof(ULONG));
        *WrittenPixels += (ULONGLONG)(x - first);
    }
}

static BOOLEAN A650BltEnsureRotateScratch(SIZE_T Bytes)
{
    PUCHAR replacement;
    if (Bytes == 0u) return FALSE;
    if (g_BltRotateScratch != NULL && g_BltRotateScratchBytes >= Bytes) {
        return TRUE;
    }
    replacement = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, Bytes, A650_POOL_TAG);
    if (replacement == NULL) {
        return FALSE;
    }
    if (g_BltRotateScratch != NULL) {
        ExFreePoolWithTag(g_BltRotateScratch, A650_POOL_TAG);
    }
    g_BltRotateScratch = replacement;
    g_BltRotateScratchBytes = Bytes;
    return TRUE;
}

/* CPU rotate-BLT used only when DXGKARG_PRESENT.Flags.Rotate is set.
 * SrcRect/DstRect and pDstSubRects remain in rotation-agnostic VidPN space;
 * destination writes and damage passed to DispPresentRects are physical. */
static BOOLEAN A650BltRotate(const A650_CMD *C, const PUCHAR SrcPixels, PUCHAR DstPixels,
                             ULONG SrcMaxW, ULONG SrcMaxH, ULONG DstMaxW, ULONG DstMaxH,
                             ULONG Rotation, BOOLEAN SwapRb, BOOLEAN ForceOpaque,
                             PULONGLONG WrittenPixels, PRECT PhysicalRects,
                             PULONG PhysicalRectCount)
{
    A650_BLT_RECT64 srcRect = A650BltRect64FromRect(&C->SrcRect);
    A650_BLT_RECT64 dstRect = A650BltRect64FromRect(&C->DstRect);
    A650_BLT_RECT64 logicalBounds, clippedDst;
    uint32_t logicalW = 0u, logicalH = 0u;
    ULONG n = C->NumRects ? C->NumRects : 1u;
    ULONG i;
    const ULONG or32 = ForceOpaque ? 0xFF000000u : 0u;

    if (WrittenPixels == NULL || PhysicalRects == NULL || PhysicalRectCount == NULL ||
        SrcPixels == NULL || DstPixels == NULL || C == NULL || C->Src == NULL || C->Dst == NULL ||
        C->Src->Desc.pitch < 4u || C->Dst->Desc.pitch < 4u ||
        SrcMaxW > C->Src->Desc.pitch / 4u || DstMaxW > C->Dst->Desc.pitch / 4u ||
        (SIZE_T)SrcMaxH > C->Src->Size / C->Src->Desc.pitch ||
        (SIZE_T)DstMaxH > C->Dst->Size / C->Dst->Desc.pitch) {
        return FALSE;
    }
    *WrittenPixels = 0u;
    *PhysicalRectCount = 0u;
    if (!a650_blt_logical_size(Rotation, DstMaxW, DstMaxH, &logicalW, &logicalH)) {
        return FALSE;
    }
    logicalBounds.left = 0;
    logicalBounds.top = 0;
    logicalBounds.right = logicalW;
    logicalBounds.bottom = logicalH;
    if (srcRect.right <= srcRect.left || srcRect.bottom <= srcRect.top ||
        dstRect.right <= dstRect.left || dstRect.bottom <= dstRect.top ||
        !a650_blt_rect_intersect(&dstRect, &logicalBounds, &clippedDst)) {
        return TRUE;
    }

    for (i = 0u; i < n; i++) {
        const RECT *rr = C->NumRects ? &C->Rects[i] : &C->DstRect;
        A650_BLT_RECT64 requested = A650BltRect64FromRect(rr);
        A650_BLT_RECT64 clipped;
        A650_BLT_RECT64 phys;
        LONGLONG top, left;
        if (!a650_blt_rect_intersect(&requested, &clippedDst, &clipped)) {
            continue;
        }
        if (!a650_blt_map_dirty_rect(Rotation, DstMaxW, DstMaxH, &clipped, &phys)) {
            continue;
        }
        if (*PhysicalRectCount < A650_CMD_MAX_RECTS) {
            RECT *out = &PhysicalRects[(*PhysicalRectCount)++];
            out->left = (LONG)phys.left;
            out->top = (LONG)phys.top;
            out->right = (LONG)phys.right;
            out->bottom = (LONG)phys.bottom;
        }

        for (top = clipped.top; top < clipped.bottom; top += 32) {
            ULONG rows = (ULONG)(((clipped.bottom - top) < 32) ?
                                 (clipped.bottom - top) : 32);
            for (left = clipped.left; left < clipped.right; left += 32) {
                ULONG cols = (ULONG)(((clipped.right - left) < 32) ?
                                     (clipped.right - left) : 32);
                ULONG ly, lx;
                int64_t sourceX[32], sourceY[32];
                UCHAR sourceXValid[32], sourceYValid[32];
                for (lx = 0u; lx < cols; lx++) {
                    sourceXValid[lx] = (UCHAR)a650_blt_map_src_axis(
                        srcRect.left, srcRect.right, dstRect.left, dstRect.right,
                        left + lx, &sourceX[lx]);
                }
                for (ly = 0u; ly < rows; ly++) {
                    sourceYValid[ly] = (UCHAR)a650_blt_map_src_axis(
                        srcRect.top, srcRect.bottom, dstRect.top, dstRect.bottom,
                        top + ly, &sourceY[ly]);
                }
                for (ly = 0u; ly < rows; ly++) {
                    for (lx = 0u; lx < cols; lx++) {
                        ULONG pixel = 0u;
                        BOOLEAN valid = FALSE;
                        if (sourceXValid[lx] && sourceYValid[ly] &&
                            sourceX[lx] >= 0 && sourceY[ly] >= 0 &&
                            sourceX[lx] < SrcMaxW && sourceY[ly] < SrcMaxH) {
                            RtlCopyMemory(&pixel,
                                SrcPixels + (SIZE_T)sourceY[ly] * C->Src->Desc.pitch +
                                            (SIZE_T)sourceX[lx] * 4u,
                                sizeof(pixel));
                            pixel = a650_blt_swizzle_px(pixel, SwapRb ? 1 : 0, or32);
                            valid = TRUE;
                        }
                        g_BltRotateTile[ly][lx] = pixel;
                        g_BltRotateValid[ly][lx] = valid ? 1u : 0u;
                    }
                }

                if (Rotation == A650_BLT_ROT_90 || Rotation == A650_BLT_ROT_270) {
                    for (lx = 0u; lx < cols; lx++) {
                        ULONG physicalY;
                        ULONG startX;
                        if (Rotation == A650_BLT_ROT_90) {
                            physicalY = DstMaxH - 1u - (ULONG)(left + lx);
                            startX = (ULONG)top;
                            for (ly = 0u; ly < rows; ly++) {
                                g_BltRotateRow[ly] = g_BltRotateTile[ly][lx];
                                g_BltRotateRowValid[ly] = g_BltRotateValid[ly][lx];
                            }
                        } else {
                            physicalY = (ULONG)(left + lx);
                            startX = DstMaxW - (ULONG)(top + rows);
                            for (ly = 0u; ly < rows; ly++) {
                                g_BltRotateRow[ly] = g_BltRotateTile[rows - 1u - ly][lx];
                                g_BltRotateRowValid[ly] = g_BltRotateValid[rows - 1u - ly][lx];
                            }
                        }
                        A650BltWriteValidRow(DstPixels, C->Dst->Desc.pitch,
                                             DstMaxW, DstMaxH, physicalY,
                                             startX, rows, g_BltRotateRow,
                                             g_BltRotateRowValid, WrittenPixels);
                    }
                } else {
                    for (ly = 0u; ly < rows; ly++) {
                        ULONG physicalY;
                        ULONG startX;
                        if (Rotation == A650_BLT_ROT_180) {
                            physicalY = DstMaxH - 1u - (ULONG)(top + ly);
                            startX = DstMaxW - (ULONG)(left + cols);
                            for (lx = 0u; lx < cols; lx++) {
                                g_BltRotateRow[lx] = g_BltRotateTile[ly][cols - 1u - lx];
                                g_BltRotateRowValid[lx] = g_BltRotateValid[ly][cols - 1u - lx];
                            }
                        } else {
                            physicalY = (ULONG)(top + ly);
                            startX = (ULONG)left;
                            for (lx = 0u; lx < cols; lx++) {
                                g_BltRotateRow[lx] = g_BltRotateTile[ly][lx];
                                g_BltRotateRowValid[lx] = g_BltRotateValid[ly][lx];
                            }
                        }
                        A650BltWriteValidRow(DstPixels, C->Dst->Desc.pitch,
                                             DstMaxW, DstMaxH, physicalY,
                                             startX, cols, g_BltRotateRow,
                                             g_BltRotateRowValid, WrittenPixels);
                    }
                }
            }
        }
    }
    if (*PhysicalRectCount != 0u) {
        DispPresentRects(C->Dst, DstPixels, PhysicalRects, *PhysicalRectCount);
    }
    return TRUE;
}

static VOID Blt(const A650_CMD *C)
{
    PMDL ms = NULL, md = NULL;
    PUCHAR s, d;
    ULONG srcMaxW = 0u, srcMaxH = 0u, dstMaxW = 0u, dstMaxH = 0u;
    ULONG i, n;
    LONGLONG dx, dy;
    BOOLEAN swapRb, forceOpaque, sameAlloc;
    BOOLEAN rotateRequested, rotated = FALSE;
    ULONG rotation = A650_BLT_ROT_IDENTITY;
    ULONGLONG copiedPixels = 0u;
    RECT rotatedRects[A650_CMD_MAX_RECTS];
    ULONG rotatedRectCount = 0u;
    A650_BLT_SAMPLE srcSample, srcRoiSample, dstBefore, dstAfter;
    A650_BLT_SAMPLE dstRoiBefore, dstRoiAfter;
    A650_BLT_RECT64 srcSampleRect, dstLogicalSampleRect, dstPhysicalSampleRect;
    A650_BLT_SOURCE_SYNC sourceSync;
    LONG diagNo;
    BOOLEAN diagEnabled;
    PUCHAR srcForCopy;

    if (C == NULL || C->Src == NULL || C->Dst == NULL) {
        return;
    }
    if ((C->Src->Desc.flags & TOPAZGPU_ALLOC_F_UBWC) != 0u ||
        (C->Dst->Desc.flags & TOPAZGPU_ALLOC_F_UBWC) != 0u) {
        static LONG s_UbwcBltSkipLog = 0;
        if (InterlockedIncrement(&s_UbwcBltSkipLog) <= 8) {
            LogPrint("ELISH_BLT_SKIP reason=UBWC srcFlags=0x%x dstFlags=0x%x\n",
                     C->Src->Desc.flags, C->Dst->Desc.flags);
        }
        return;
    }
    if (C->Src->Bo != NULL) {
        ULONG waitFence = MsmPresentFence(C->Src);
        if (waitFence != 0u && !HwIsFenceDonePublic(waitFence)) {
            (void)HwWaitFenceEx(waitFence, 250u, FALSE);
        }
    }
    s = View(C->Src, C->SrcSeg, C->SrcAddr, &ms);
    d = View(C->Dst, C->DstSeg, C->DstAddr, &md);
    if (s == NULL || d == NULL ||
        !A650BltGetSurfaceLimits(C->Src, &srcMaxW, &srcMaxH) ||
        !A650BltGetSurfaceLimits(C->Dst, &dstMaxW, &dstMaxH)) {
        LogPrint("ELISH_BLT_SKIP reason=MAP_OR_LAYOUT src=%p dst=%p srcPitch=%u dstPitch=%u srcSize=%llu dstSize=%llu\n",
                 s, d, C->Src->Desc.pitch, C->Dst->Desc.pitch,
                 (ULONGLONG)C->Src->Size, (ULONGLONG)C->Dst->Size);
        GartUnmapVa(s, ms);
        GartUnmapVa(d, md);
        return;
    }

    swapRb = (BOOLEAN)((IsRgba32Format(C->Src->Desc.format) && IsBgra32Format(C->Dst->Desc.format)) ||
                       (IsBgra32Format(C->Src->Desc.format) && IsRgba32Format(C->Dst->Desc.format)));
    forceOpaque = (BOOLEAN)(C->Dst->Desc.format == D3DDDIFMT_X8R8G8B8 ||
                            C->Dst->Desc.format == D3DDDIFMT_X8B8G8R8);
    sameAlloc = (BOOLEAN)(C->Src == C->Dst ||
                          (C->Src->Bo != NULL && C->Src->Bo == C->Dst->Bo));
    rotateRequested = (BOOLEAN)((C->PresentFlags & A650_PRESENT_FLAG_ROTATE) != 0u);
    if (rotateRequested) {
        rotation = C->Rotation;
        if (rotation < A650_BLT_ROT_IDENTITY || rotation > A650_BLT_ROT_270) {
            LogPrint("ELISH_BLT_SKIP reason=INVALID_ROTATION flags=0x%x rotation=%u\n",
                     C->PresentFlags, rotation);
            GartUnmapVa(s, ms);
            GartUnmapVa(d, md);
            return;
        }
        rotated = (BOOLEAN)(rotation != A650_BLT_ROT_IDENTITY);
    }
    diagNo = InterlockedIncrement(&g_BltDiagCount);
    diagEnabled = (BOOLEAN)(diagNo <= 48 || (diagNo % 64) == 0);

    /* Synchronize the GPU/device-written source before sampling or copying it.
     * A failed/unknown cache mapping is not safe to read optimistically: skip
     * this BLT rather than copying stale zeroes over the last valid desktop. */
    if (!A650BltSyncSourceForCpuRead(C->Src, ms, &sourceSync)) {
        LogPrint("ELISH_BLT_SOURCE_SYNC_FAIL #%ld alloc=%p mdl=%p path=%u known=%u coherent=%u required=%u attempted=%u irql=%u; BLT skipped\n",
                 diagNo, C->Src, sourceSync.Mdl, sourceSync.MappingPath,
                 sourceSync.CacheStateKnown ? 1u : 0u,
                 sourceSync.CacheCoherent ? 1u : 0u,
                 sourceSync.FlushRequired ? 1u : 0u,
                 sourceSync.FlushAttempted ? 1u : 0u, (ULONG)sourceSync.Irql);
        GartUnmapVa(s, ms);
        GartUnmapVa(d, md);
        return;
    }
    if (diagEnabled) {
        LogPrint("ELISH_BLT_SOURCE_SYNC #%ld alloc=%p mdl=%p path=%u known=%u coherent=%u required=%u attempted=%u flushed=%u irql=%u size=%llu\n",
                 diagNo, C->Src, sourceSync.Mdl, sourceSync.MappingPath,
                 sourceSync.CacheStateKnown ? 1u : 0u,
                 sourceSync.CacheCoherent ? 1u : 0u,
                 sourceSync.FlushRequired ? 1u : 0u,
                 sourceSync.FlushAttempted ? 1u : 0u,
                 sourceSync.Flushed ? 1u : 0u, (ULONG)sourceSync.Irql,
                 (ULONGLONG)C->Src->Size);
    }

    if (diagEnabled) {
        A650BltSampleSurface(s, srcMaxW, srcMaxH, C->Src->Desc.pitch, &srcSample);
        A650BltSampleSurface(d, dstMaxW, dstMaxH, C->Dst->Desc.pitch, &dstBefore);
        srcSampleRect = A650BltRect64FromRect(&C->SrcRect);
        dstLogicalSampleRect = A650BltRect64FromRect(&C->DstRect);
        dstPhysicalSampleRect = dstLogicalSampleRect;
        if (rotated) {
            A650_BLT_RECT64 logicalBounds, clipped;
            uint32_t logicalW = 0u, logicalH = 0u;
            if (a650_blt_logical_size(rotation, dstMaxW, dstMaxH, &logicalW, &logicalH)) {
                logicalBounds.left = 0;
                logicalBounds.top = 0;
                logicalBounds.right = logicalW;
                logicalBounds.bottom = logicalH;
                if (a650_blt_rect_intersect(&dstLogicalSampleRect, &logicalBounds, &clipped) &&
                    a650_blt_map_dirty_rect(rotation, dstMaxW, dstMaxH, &clipped, &dstPhysicalSampleRect)) {
                    /* ROI now uses physical panel coordinates. */
                } else {
                    dstPhysicalSampleRect.left = dstPhysicalSampleRect.top = 0;
                    dstPhysicalSampleRect.right = dstPhysicalSampleRect.bottom = 0;
                }
            }
        }
        A650BltSampleRect(s, srcMaxW, srcMaxH, C->Src->Desc.pitch,
                          &srcSampleRect, &srcRoiSample);
        A650BltSampleRect(d, dstMaxW, dstMaxH, C->Dst->Desc.pitch,
                          &dstPhysicalSampleRect, &dstRoiBefore);
        A650BltLogSampleMask(diagNo, "SRC", &srcRoiSample);
    }
    srcForCopy = s;

    if (rotated) {
        if (sameAlloc) {
            SIZE_T snapshotBytes = (SIZE_T)C->Src->Desc.pitch * srcMaxH;
            if (snapshotBytes == 0u || snapshotBytes > C->Src->Size ||
                !A650BltEnsureRotateScratch(snapshotBytes)) {
                LogPrint("ELISH_BLT_SKIP reason=ROTATE_ALIAS_SCRATCH size=%llu alloc=%llu\n",
                         (ULONGLONG)snapshotBytes, (ULONGLONG)C->Src->Size);
                GartUnmapVa(s, ms);
                GartUnmapVa(d, md);
                return;
            }
            RtlCopyMemory(g_BltRotateScratch, s, snapshotBytes);
            srcForCopy = g_BltRotateScratch;
        }
        if (!A650BltRotate(C, srcForCopy, d, srcMaxW, srcMaxH, dstMaxW, dstMaxH,
                           rotation, swapRb, forceOpaque, &copiedPixels,
                           rotatedRects, &rotatedRectCount)) {
            LogPrint("ELISH_BLT_SKIP reason=ROTATE_VALIDATION flags=0x%x rotation=%u src=%ux%u dst=%ux%u\n",
                     C->PresentFlags, rotation, srcMaxW, srcMaxH, dstMaxW, dstMaxH);
            GartUnmapVa(s, ms);
            GartUnmapVa(d, md);
            return;
        }
    } else {
        dx = (LONGLONG)C->SrcRect.left - (LONGLONG)C->DstRect.left;
        dy = (LONGLONG)C->SrcRect.top - (LONGLONG)C->DstRect.top;
        n = C->NumRects ? C->NumRects : 1u;
        for (i = 0u; i < n; i++) {
            const RECT *rr = C->NumRects ? &C->Rects[i] : &C->DstRect;
            LONGLONG left = rr->left, top = rr->top, right = rr->right, bottom = rr->bottom;
            LONGLONG w, h;
            if (left < 0) left = 0;
            if (top < 0) top = 0;
            if (right > dstMaxW) right = dstMaxW;
            if (bottom > dstMaxH) bottom = dstMaxH;
            if (left + dx < 0) left = -dx;
            if (top + dy < 0) top = -dy;
            if (right + dx > srcMaxW) right = srcMaxW - dx;
            if (bottom + dy > srcMaxH) bottom = srcMaxH - dy;
            w = right - left;
            h = bottom - top;
            if (w <= 0 || h <= 0) continue;
            if (sameAlloc && dx == 0 && dy == 0 && !swapRb && !forceOpaque) continue;
            copiedPixels += (ULONGLONG)w * (ULONGLONG)h;
            if (!sameAlloc && g_BltWorkerCount > 0u &&
                h >= A650_BLT_PARALLEL_MIN_ROWS &&
                w * h >= A650_BLT_PARALLEL_MIN_PIXELS) {
                PVOID doneObjs[ENG_BLT_HELPERS];
                ULONG k;
                int64_t y0 = 0, y1 = 0;
                g_BltJob.DstBase = d;
                g_BltJob.SrcBase = s;
                g_BltJob.DstPitch = C->Dst->Desc.pitch;
                g_BltJob.SrcPitch = C->Src->Desc.pitch;
                g_BltJob.TotalBands = g_BltWorkerCount + 1u;
                g_BltJob.Left = left;
                g_BltJob.Dx = dx;
                g_BltJob.Dy = dy;
                g_BltJob.Width = w;
                g_BltJob.Top = top;
                g_BltJob.Bottom = bottom;
                g_BltJob.SwapRb = swapRb;
                g_BltJob.ForceOpaque = forceOpaque;
                KeMemoryBarrier();
                for (k = 0u; k < g_BltWorkerCount; k++) {
                    doneObjs[k] = &g_BltDone[k];
                    KeResetEvent(&g_BltDone[k]);
                    KeSetEvent(&g_BltKick[k], IO_VIDEO_INCREMENT, FALSE);
                }
                a650_blt_band_range(top, bottom, 0u, g_BltWorkerCount + 1u, &y0, &y1);
                EngBltCopyBand(&g_BltJob, (LONGLONG)y0, (LONGLONG)y1);
                (void)KeWaitForMultipleObjects(g_BltWorkerCount, doneObjs, WaitAll,
                                               Executive, KernelMode, FALSE, NULL, NULL);
            } else if (sameAlloc && dy < 0) {
                for (LONGLONG y = bottom - 1; y >= top; y--) {
                    PUCHAR dstRow = d + (SIZE_T)y * C->Dst->Desc.pitch + (SIZE_T)left * 4u;
                    const UCHAR *srcRow = s + (SIZE_T)(y + dy) * C->Src->Desc.pitch + (SIZE_T)(left + dx) * 4u;
                    a650_blt_row_fast((uint32_t *)dstRow, (const uint32_t *)srcRow,
                                      w, swapRb ? 1 : 0, forceOpaque ? 1 : 0);
                }
            } else if (sameAlloc && dy == 0 && dx < 0) {
                const ULONG or32 = forceOpaque ? 0xFF000000u : 0u;
                for (LONGLONG y = top; y < bottom; y++) {
                    PULONG dstRow = (PULONG)(d + (SIZE_T)y * C->Dst->Desc.pitch + (SIZE_T)left * 4u);
                    const ULONG *srcRow = (const ULONG *)(s + (SIZE_T)y * C->Src->Desc.pitch + (SIZE_T)(left + dx) * 4u);
                    for (LONGLONG x = w - 1; x >= 0; x--) {
                        dstRow[x] = a650_blt_swizzle_px(srcRow[x], swapRb ? 1 : 0, or32);
                    }
                }
            } else {
                for (LONGLONG y = top; y < bottom; y++) {
                    PUCHAR dstRow = d + (SIZE_T)y * C->Dst->Desc.pitch + (SIZE_T)left * 4u;
                    const UCHAR *srcRow = s + (SIZE_T)(y + dy) * C->Src->Desc.pitch + (SIZE_T)(left + dx) * 4u;
                    a650_blt_row_fast((uint32_t *)dstRow, (const uint32_t *)srcRow,
                                      w, swapRb ? 1 : 0, forceOpaque ? 1 : 0);
                }
            }
        }
        DispPresentRects(C->Dst, d, C->NumRects ? C->Rects : &C->DstRect, n);
    }

    if (diagEnabled) {
        A650BltSampleSurface(d, dstMaxW, dstMaxH, C->Dst->Desc.pitch, &dstAfter);
        A650BltSampleRect(d, dstMaxW, dstMaxH, C->Dst->Desc.pitch,
                          &dstPhysicalSampleRect, &dstRoiAfter);
        A650BltLogSampleMask(diagNo, "DST_AFTER", &dstRoiAfter);
    }
    if (diagEnabled) {
        LogPrint("ELISH_BLT_COPY #%ld rf=%u pathRot=%u usedRot=%u flags=0x%x src=%p %ux%u pitch=%u size=%llu dst=%p %ux%u pitch=%u size=%llu alias=%u copied=%llu\n",
                 diagNo, rotateRequested ? 1u : 0u, rotation, rotated ? 1u : 0u,
                 C->PresentFlags, s, srcMaxW, srcMaxH, C->Src->Desc.pitch,
                 (ULONGLONG)C->Src->Size, d, dstMaxW, dstMaxH,
                 C->Dst->Desc.pitch, (ULONGLONG)C->Dst->Size,
                 sameAlloc ? 1u : 0u, copiedPixels);
        LogPrint("ELISH_BLT_RECT #%ld src=(%ld,%ld,%ld,%ld) dst=(%ld,%ld,%ld,%ld) subRects=%u physicalRects=%u swapRB=%u opaque=%u\n",
                 diagNo, C->SrcRect.left, C->SrcRect.top, C->SrcRect.right, C->SrcRect.bottom,
                 C->DstRect.left, C->DstRect.top, C->DstRect.right, C->DstRect.bottom,
                 C->NumRects, rotatedRectCount, swapRb ? 1u : 0u, forceOpaque ? 1u : 0u);
        LogPrint("ELISH_BLT_SOURCE #%ld full=(nz=%u p0=%08x pc=%08x plast=%08x hash=%016llx) roi=(nz=%u p0=%08x pc=%08x plast=%08x hash=%016llx)\n",
                 diagNo, srcSample.Nz16, srcSample.Pixel00, srcSample.PixelCenter,
                 srcSample.PixelLast, srcSample.Hash16,
                 srcRoiSample.Nz16, srcRoiSample.Pixel00, srcRoiSample.PixelCenter,
                 srcRoiSample.PixelLast, srcRoiSample.Hash16);
        LogPrint("ELISH_BLT_TARGET_BEFORE #%ld full=(nz=%u p0=%08x pc=%08x plast=%08x hash=%016llx) roi=(nz=%u p0=%08x pc=%08x plast=%08x hash=%016llx)\n",
                 diagNo, dstBefore.Nz16, dstBefore.Pixel00, dstBefore.PixelCenter,
                 dstBefore.PixelLast, dstBefore.Hash16,
                 dstRoiBefore.Nz16, dstRoiBefore.Pixel00, dstRoiBefore.PixelCenter,
                 dstRoiBefore.PixelLast, dstRoiBefore.Hash16);
        LogPrint("ELISH_BLT_TARGET_AFTER #%ld full=(nz=%u p0=%08x pc=%08x plast=%08x hash=%016llx) roi=(nz=%u p0=%08x pc=%08x plast=%08x hash=%016llx)\n",
                 diagNo, dstAfter.Nz16, dstAfter.Pixel00, dstAfter.PixelCenter,
                 dstAfter.PixelLast, dstAfter.Hash16,
                 dstRoiAfter.Nz16, dstRoiAfter.Pixel00, dstRoiAfter.PixelCenter,
                 dstRoiAfter.PixelLast, dstRoiAfter.Hash16);
        if (rotated && rotatedRectCount != 0u) {
            LogPrint("ELISH_BLT_ROTATED_DAMAGE #%ld firstPhysical=(%ld,%ld,%ld,%ld) count=%u\n",
                     diagNo, rotatedRects[0].left, rotatedRects[0].top,
                     rotatedRects[0].right, rotatedRects[0].bottom, rotatedRectCount);
        }
    }
    GartUnmapVa(s, ms);
    GartUnmapVa(d, md);
}

static VOID Fill(const A650_CMD *C)
{
    PMDL md = NULL;
    PUCHAR d;
    ULONG i, n = C->NumRects ? C->NumRects : 1u;

    if (C->Dst == NULL) {
        return;
    }
    if ((C->Dst->Desc.flags & TOPAZGPU_ALLOC_F_UBWC) != 0u) {
        return;
    }
    d = View(C->Dst, C->DstSeg, C->DstAddr, &md);
    if (d == NULL || C->Dst->Desc.pitch < 4u) {
        GartUnmapVa(d, md);
        return;
    }
    {
        LONG dstMaxW = (LONG)C->Dst->Desc.width;
        LONG dstMaxH = (LONG)C->Dst->Desc.height;
        LONG dstPitchW = (LONG)(C->Dst->Desc.pitch / 4u);
        LONG dstSizeH = (LONG)(C->Dst->Size / C->Dst->Desc.pitch);
        if (dstPitchW < dstMaxW) dstMaxW = dstPitchW;
        if (dstSizeH < dstMaxH) dstMaxH = dstSizeH;

        for (i = 0; i < n; i++) {
            RECT r = C->NumRects ? C->Rects[i] : C->DstRect;
            if (r.left < 0) r.left = 0;
            if (r.top < 0) r.top = 0;
            if (r.right > dstMaxW) r.right = dstMaxW;
            if (r.bottom > dstMaxH) r.bottom = dstMaxH;
            for (LONG y = r.top; y < r.bottom; y++) {
                PULONG row = (PULONG)(d + (SIZE_T)y * C->Dst->Desc.pitch);
                for (LONG x = r.left; x < r.right; x++) {
                    row[x] = C->Color;
                }
            }
        }
    }
    DispPresentRects(C->Dst, d, C->NumRects ? C->Rects : &C->DstRect, n);
    GartUnmapVa(d, md);
}

static VOID PagingFill(const A650_CMD *C)
{
    PULONG d = (PULONG)AllocPixels(C->Dst);
    SIZE_T i, n = C->Bytes / 4u;

    if (d == NULL || C->Dst == NULL) {
        return;
    }
    if (n * 4u > C->Dst->Size) {
        n = C->Dst->Size / 4u;
    }
    for (i = 0; i < n; i++) {
        d[i] = C->Color;
    }
}

static VOID Execute(const ENG_ITEM *It)
{
    ULONG off;

    for (off = 0; off + sizeof(A650_CMD) <= It->Bytes; off += (ULONG)sizeof(A650_CMD)) {
        const A650_CMD *c = (const A650_CMD *)(It->Cmds + off);
        switch (c->Op) {
        case A650_CMD_BLT:
            Blt(c);
            break;
        case A650_CMD_FILL:
            Fill(c);
            break;
        case A650_CMD_PG_FILL:
            PagingFill(c);
            break;
        default:
            break;
        }
    }
}

static KSTART_ROUTINE EngThread;
static VOID EngThread(PVOID Ctx)
{
    PVOID objs[2] = { &g_Kick, &g_Stop };
    KIRQL irql;
    NTSTATUS st;

    UNREFERENCED_PARAMETER(Ctx);
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    if (KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS) >= 8u) {
        KeSetSystemAffinityThreadEx((KAFFINITY)0xF8u); /* SM8550 Gold (A715/A710) + Prime (X3) */
    }
    for (;;) {
        st = KeWaitForMultipleObjects(2, objs, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
        for (;;) {
            ENG_ITEM *it = NULL;
            KeAcquireSpinLock(&g_QueueLock, &irql);
            it = DequeueHighestPrioLocked();
            if (it != NULL) {
                InterlockedDecrement(&g_QueueDepth);
            }
            KeReleaseSpinLock(&g_QueueLock, irql);
            if (it == NULL) {
                break;
            }
            if (it->IsPreempt) {
                ULONG fence = it->Fence;
                ULONG node = it->NodeOrdinal;
                BOOLEAN wasStatic = it->IsStatic;
                HwTriggerPreempt(0u);
                KeAcquireSpinLock(&g_QueueLock, &irql);
                if (wasStatic) {
                    it->IsStatic = FALSE;
                }
                if (InterlockedDecrement(&g_RealWorkPending) <= 0) {
                    InterlockedExchange(&g_RealWorkPending, 0);
                    InterlockedExchange(&g_AbortStall, 0);
                } else if (AllQueuesEmptyLocked()) {
                    InterlockedExchange(&g_AbortStall, 0);
                }
                KeReleaseSpinLock(&g_QueueLock, irql);
                if (!wasStatic) {
                    ExFreePoolWithTag(it, A650_POOL_TAG);
                }
                g_Done(g_DoneCtx, node, fence, TRUE);
                continue;
            }
            BOOLEAN isRealWork = (BOOLEAN)(it->IsPaging || it->Bytes != 0u || it->Prio == 0u);
            {
                LONG traceNo = InterlockedIncrement(&g_ExecTraceCount);
                ULONG firstOp = 0u;
                if (it->Bytes >= sizeof(firstOp)) RtlCopyMemory(&firstOp, it->Cmds, sizeof(firstOp));
                if (traceNo <= 64 || (traceNo % 128) == 0) {
                    LogPrint("ELISH_ENG_EXEC #%ld node=%u fence=%u hwFence=%u bytes=%u op0=0x%x paging=%u prio=%u ownerPid=%u critical=%u real=%u queueDepth=%ld realPending=%ld wedged=%u\n",
                             traceNo, it->NodeOrdinal, it->Fence, it->HwFence,
                             it->Bytes, firstOp, it->IsPaging ? 1u : 0u,
                             it->Prio, it->OwnerPid, it->IsCritical ? 1u : 0u,
                             isRealWork ? 1u : 0u,
                             InterlockedCompareExchange(&g_QueueDepth, 0, 0),
                             InterlockedCompareExchange(&g_RealWorkPending, 0, 0),
                             HwWedged() ? 1u : 0u);
                }
            }
            Execute(it);
            if (isRealWork) {
                if (InterlockedDecrement(&g_RealWorkPending) <= 0) {
                    InterlockedExchange(&g_RealWorkPending, 0);
                    InterlockedExchange(&g_AbortStall, 0);
                }
            }
            /* Synchronize on genuine in-flight Adreno 650 hardware fence via GIC_SPI 300 IRQ
             * and account exact per-PID GMU hardware GPU busy cycles (plus orphan non-D3D11
             * Vulkan/OpenGL/D3D12 busy cycles) on Node 0 (3D) telemetry submits for Task Manager.
             * Any real Blt/Flip/Paging/Scanout/Preempt immediately wakes g_PerfWake (<5 us) and
             * refunds any unspent microseconds so zero GPU busy time is lost under high-FPS Flip. */
            if (!isRealWork &&
                InterlockedCompareExchange(&g_RealWorkPending, 0, 0) == 0 &&
                InterlockedCompareExchange(&g_ScanKick, 0, 0) == 0 &&
                InterlockedCompareExchange(&g_QueueDepth, 0, 0) == 0) {
                /* High-resolution closed-loop GMU busy-cycle pacing for Task Manager Node 0:
                 *   1. Never sleep while another Node 0 item is already queued (g_QueueDepth > 0)
                 *      so concurrent D3D11/DWM/browser submissions cannot back up behind telemetry.
                 *   2. Cap each pacing slice at 3000 us and coalesce <400 us slivers.
                 *   3. Use EX_TIMER_HIGH_RESOLUTION and strictly debit any timer oversleep
                 *      (actualUs > remUs) via HwDebitPidBusyUs() so DXGK Node 0 utilization
                 *      tracks real GMU busyCycles 1:1 instead of inflating on coarse timer ticks. */
                LARGE_INTEGER freq = { 0 };
                LARGE_INTEGER now = KeQueryPerformanceCounter(&freq);
                ULONG budgetUs = HwTakePidBusyUs(it->OwnerPid, it->IsCritical, 3000u);
                if (budgetUs > 0u && freq.QuadPart > 0) {
                    LONGLONG activeStart = (g_PerfLastDoneQpc > it->SubmitQpc.QuadPart)
                        ? g_PerfLastDoneQpc : it->SubmitQpc.QuadPart;
                    ULONGLONG countedUs = (now.QuadPart > activeStart)
                        ? (((ULONGLONG)(now.QuadPart - activeStart) * 1000000ULL) / (ULONGLONG)freq.QuadPart)
                        : 0ULL;
                    if ((ULONGLONG)budgetUs > countedUs) {
                        ULONGLONG remUs = (ULONGLONG)budgetUs - countedUs;
                        if (remUs < 400ULL) {
                            HwRefundPidBusyUs(it->OwnerPid, (ULONG)remUs);
                        } else {
                            BOOLEAN canWait = FALSE;
                            KeAcquireSpinLock(&g_QueueLock, &irql);
                            if (InterlockedCompareExchange(&g_RealWorkPending, 0, 0) == 0 &&
                                InterlockedCompareExchange(&g_ScanKick, 0, 0) == 0 &&
                                InterlockedCompareExchange(&g_QueueDepth, 0, 0) == 0) {
                                KeResetEvent(&g_PerfWake);
                                canWait = TRUE;
                            }
                            KeReleaseSpinLock(&g_QueueLock, irql);
                            if (canWait) {
                                LARGE_INTEGER waitStart = KeQueryPerformanceCounter(NULL);
                                if (g_PerfTimer != NULL) {
                                    EXT_SET_PARAMETERS tp;
                                    ExInitializeSetTimerParameters(&tp);
                                    tp.NoWakeTolerance = 0;
                                    KeResetEvent(&g_PerfTimerEvent);
                                    ExSetTimer(g_PerfTimer, -((LONGLONG)remUs * 10LL), 0LL, &tp);
                                    PVOID waitObjs[3] = { &g_Stop, &g_PerfWake, &g_PerfTimerEvent };
                                    (void)KeWaitForMultipleObjects(3, waitObjs, WaitAny, Executive, KernelMode, FALSE, NULL, NULL);
                                    (void)ExCancelTimer(g_PerfTimer, NULL);
                                } else {
                                    PVOID waitObjs[2] = { &g_Stop, &g_PerfWake };
                                    LARGE_INTEGER delay;
                                    delay.QuadPart = -((LONGLONG)remUs * 10LL);
                                    (void)KeWaitForMultipleObjects(2, waitObjs, WaitAny, Executive, KernelMode, FALSE, &delay, NULL);
                                }
                                LARGE_INTEGER waitEnd = KeQueryPerformanceCounter(NULL);
                                ULONGLONG actualUs = (waitEnd.QuadPart > waitStart.QuadPart)
                                    ? (((ULONGLONG)(waitEnd.QuadPart - waitStart.QuadPart) * 1000000ULL) / (ULONGLONG)freq.QuadPart)
                                    : 0ULL;
                                if (actualUs + 50ULL < remUs) {
                                    HwRefundPidBusyUs(it->OwnerPid, (ULONG)(remUs - actualUs));
                                } else if (actualUs > remUs + 50ULL) {
                                    ULONGLONG ov = actualUs - remUs;
                                    if (ov > 60000ULL) ov = 60000ULL;
                                    HwDebitPidBusyUs(it->OwnerPid, (ULONG)ov);
                                }
                            } else {
                                HwRefundPidBusyUs(it->OwnerPid, (ULONG)remUs);
                            }
                        }
                    }
                }
                g_PerfLastDoneQpc = KeQueryPerformanceCounter(NULL).QuadPart;
            }
            g_Done(g_DoneCtx, it->NodeOrdinal, it->Fence, FALSE);
            if (it->IsStatic) {
                KeAcquireSpinLock(&g_QueueLock, &irql);
                it->IsStatic = FALSE;
                KeReleaseSpinLock(&g_QueueLock, irql);
            } else {
                ExFreePoolWithTag(it, A650_POOL_TAG);
            }
        }
        if (InterlockedExchange(&g_ScanKick, 0)) {
            DispScanoutWork();
        }
        {
            LONG targetF = InterlockedExchange(&g_FStatePending, -1);
            if (targetF >= 0) {
                (void)HwSetPowerFState((UINT)targetF);
            }
        }
        if (st == STATUS_WAIT_1) {
            break;
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS EngStart(A650_FENCE_DONE Done, PVOID Ctx)
{
    HANDLE th = NULL;
    NTSTATUS st;

    if (g_Thread != NULL) {
        return STATUS_SUCCESS;
    }
    for (ULONG n = 0; n < A650_NUM_NODES; n++) {
        InitializeListHead(&g_NodeQueues[n]);
        g_NodeHighPrioCount[n] = 0u;
    }
    KeInitializeSpinLock(&g_QueueLock);
    KeInitializeEvent(&g_Kick, SynchronizationEvent, FALSE);
    KeInitializeEvent(&g_Stop, NotificationEvent, FALSE);
    KeInitializeEvent(&g_PerfWake, NotificationEvent, FALSE);
    KeInitializeEvent(&g_PerfTimerEvent, NotificationEvent, FALSE);
    if (g_PerfTimer == NULL) {
        /* EX_TIMER_HIGH_RESOLUTION and EX_TIMER_NO_WAKE are mutually exclusive per WDK
         * ExAllocateTimer documentation (combining both fails with NULL or bugchecks). */
        g_PerfTimer = ExAllocateTimer(EngPerfTimerCb, NULL, EX_TIMER_HIGH_RESOLUTION);
        if (g_PerfTimer == NULL) {
            LogPrint("eng: ExAllocateTimer(EX_TIMER_HIGH_RESOLUTION) failed\n");
        }
    }
    g_Done = Done;
    g_DoneCtx = Ctx;
    g_ScanKick = 0;
    g_FStatePending = -1;
    g_AbortStall = 0;
    g_QueueDepth = 0;
    g_RealWorkPending = 0;
    g_PerfLastDoneQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    RtlZeroMemory(g_PreemptSlots, sizeof(g_PreemptSlots));
    RtlZeroMemory(g_RenderSlots, sizeof(g_RenderSlots));
    KeInitializeEvent(&g_BltStop, NotificationEvent, FALSE);
    g_BltWorkerCount = 0u;
    for (ULONG k = 0u; k < ENG_BLT_HELPERS; k++) {
        HANDLE wth = NULL;
        PKTHREAD wobj = NULL;
        g_BltWorkers[k] = NULL;
        KeInitializeEvent(&g_BltKick[k], SynchronizationEvent, FALSE);
        KeInitializeEvent(&g_BltDone[k], SynchronizationEvent, FALSE);
        if (!NT_SUCCESS(PsCreateSystemThread(&wth, THREAD_ALL_ACCESS, NULL, NULL, NULL,
                                             EngBltWorkerThread, (PVOID)(ULONG_PTR)k))) {
            break;
        }
        if (NT_SUCCESS(ObReferenceObjectByHandle(wth, SYNCHRONIZE, *PsThreadType, KernelMode,
                                                 (PVOID *)&wobj, NULL))) {
            g_BltWorkers[k] = wobj;
            g_BltWorkerCount = k + 1u;
        }
        ZwClose(wth);
        if (g_BltWorkers[k] == NULL) {
            break;
        }
    }
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, EngThread, NULL);
    if (!NT_SUCCESS(st)) {
        KeSetEvent(&g_BltStop, IO_NO_INCREMENT, FALSE);
        for (ULONG k = 0u; k < g_BltWorkerCount; k++) {
            if (g_BltWorkers[k] != NULL) {
                KeWaitForSingleObject(g_BltWorkers[k], Executive, KernelMode, FALSE, NULL);
                ObDereferenceObject(g_BltWorkers[k]);
                g_BltWorkers[k] = NULL;
            }
        }
        g_BltWorkerCount = 0u;
        if (g_PerfTimer != NULL) {
            ExDeleteTimer(g_PerfTimer, TRUE, TRUE, NULL);
            g_PerfTimer = NULL;
        }
        return st;
    }
    st = ObReferenceObjectByHandle(th, SYNCHRONIZE, *PsThreadType, KernelMode, (PVOID *)&g_Thread, NULL);
    ZwClose(th);
    if (!NT_SUCCESS(st)) {
        g_Thread = NULL;
    }
    return st;
}

VOID EngStop(VOID)
{
    if (g_Thread == NULL) {
        return;
    }
    InterlockedExchange(&g_AbortStall, 1);
    KeSetEvent(&g_PerfWake, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&g_Stop, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(g_Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(g_Thread);
    g_Thread = NULL;
    /* EngThread has exited so no further Blt jobs can be dispatched; now stop Blt helpers cleanly. */
    KeSetEvent(&g_BltStop, IO_NO_INCREMENT, FALSE);
    for (ULONG k = 0u; k < g_BltWorkerCount; k++) {
        if (g_BltWorkers[k] != NULL) {
            KeWaitForSingleObject(g_BltWorkers[k], Executive, KernelMode, FALSE, NULL);
            ObDereferenceObject(g_BltWorkers[k]);
            g_BltWorkers[k] = NULL;
        }
    }
    g_BltWorkerCount = 0u;
    if (g_BltRotateScratch != NULL) {
        ExFreePoolWithTag(g_BltRotateScratch, A650_POOL_TAG);
        g_BltRotateScratch = NULL;
        g_BltRotateScratchBytes = 0u;
    }
    if (g_PerfTimer != NULL) {
        ExDeleteTimer(g_PerfTimer, TRUE, TRUE, NULL);
        g_PerfTimer = NULL;
    }
    for (ULONG n = 0; n < A650_NUM_NODES; n++) {
        while (!IsListEmpty(&g_NodeQueues[n])) {
            ENG_ITEM *it = CONTAINING_RECORD(RemoveHeadList(&g_NodeQueues[n]), ENG_ITEM, Link);
            if (it->IsStatic) {
                it->IsStatic = FALSE;
            } else {
                ExFreePoolWithTag(it, A650_POOL_TAG);
            }
        }
        g_NodeHighPrioCount[n] = 0u;
    }
    g_QueueDepth = 0;
    g_RealWorkPending = 0;
    g_AbortStall = 0;
    g_FStatePending = -1;
}

NTSTATUS EngSubmitNodePrioEx(ULONG NodeOrdinal, const VOID *Cmds, ULONG Bytes, ULONG Fence,
                             BOOLEAN IsPaging, ULONG Prio, ULONG OwnerPid, BOOLEAN IsCritical)
{
    ENG_ITEM *it = NULL;
    KIRQL irql;
    ULONG node = (NodeOrdinal < A650_NUM_NODES) ? NodeOrdinal : 0u;
    ULONG ring = A650SchedClampPrio(IsPaging ? 0u : Prio);
    BOOLEAN isRealWork = (BOOLEAN)(IsPaging || Bytes != 0u || ring == 0u);
    LARGE_INTEGER subQpc = KeQueryPerformanceCounter(NULL);

    if (g_Thread == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (isRealWork) {
        InterlockedExchange(&g_AbortStall, 1);
    }
    if (Bytes == 0u) {
        KeAcquireSpinLock(&g_QueueLock, &irql);
        for (ULONG i = 0; i < RTL_NUMBER_OF(g_RenderSlots); i++) {
            if (!g_RenderSlots[i].IsStatic) {
                it = &g_RenderSlots[i];
                it->IsStatic = TRUE;
                break;
            }
        }
        if (it != NULL) {
            it->SubmitQpc = subQpc;
            it->NodeOrdinal = node;
            it->Fence = Fence;
            it->HwFence = 0u;
            it->OwnerPid = OwnerPid;
            it->Bytes = 0u;
            it->Prio = ring;
            it->IsPaging = IsPaging;
            it->IsPreempt = FALSE;
            it->IsCritical = IsCritical;
            InsertTailList(&g_NodeQueues[node], &it->Link);
            if (ring == 0u) {
                g_NodeHighPrioCount[node]++;
            }
            InterlockedIncrement(&g_QueueDepth);
            if (isRealWork) {
                InterlockedIncrement(&g_RealWorkPending);
                KeSetEvent(&g_PerfWake, IO_NO_INCREMENT, FALSE);
            }
            KeReleaseSpinLock(&g_QueueLock, irql);
            KeSetEvent(&g_Kick, IO_NO_INCREMENT, FALSE);
            return STATUS_SUCCESS;
        }
        KeReleaseSpinLock(&g_QueueLock, irql);
    }
    it = (ENG_ITEM *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                     FIELD_OFFSET(ENG_ITEM, Cmds) + (SIZE_T)Bytes + 1u,
                                     A650_POOL_TAG);
    if (it == NULL) {
        return STATUS_NO_MEMORY;
    }
    it->SubmitQpc = subQpc;
    it->NodeOrdinal = node;
    it->Fence = Fence;
    it->HwFence = 0u;
    it->OwnerPid = OwnerPid;
    it->Bytes = Bytes;
    it->Prio = ring;
    it->IsPaging = IsPaging;
    it->IsPreempt = FALSE;
    it->IsStatic = FALSE;
    it->IsCritical = IsCritical;
    if (Bytes != 0u && Cmds != NULL) {
        RtlCopyMemory(it->Cmds, Cmds, Bytes);
    }
    KeAcquireSpinLock(&g_QueueLock, &irql);
    InsertTailList(&g_NodeQueues[node], &it->Link);
    if (ring == 0u) {
        g_NodeHighPrioCount[node]++;
    }
    InterlockedIncrement(&g_QueueDepth);
    if (isRealWork) {
        InterlockedIncrement(&g_RealWorkPending);
        KeSetEvent(&g_PerfWake, IO_NO_INCREMENT, FALSE);
    }
    KeReleaseSpinLock(&g_QueueLock, irql);
    KeSetEvent(&g_Kick, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

NTSTATUS EngSubmitNodePrio(ULONG NodeOrdinal, const VOID *Cmds, ULONG Bytes, ULONG Fence, BOOLEAN IsPaging, ULONG Prio)
{
    return EngSubmitNodePrioEx(NodeOrdinal, Cmds, Bytes, Fence, IsPaging, Prio, 0u, FALSE);
}

NTSTATUS EngSubmit(const VOID *Cmds, ULONG Bytes, ULONG Fence, BOOLEAN IsPaging)
{
    return EngSubmitNodePrio(IsPaging ? A650_NODE_PAGING : A650_NODE_3D, Cmds, Bytes, Fence, IsPaging, IsPaging ? 0u : 2u);
}

NTSTATUS EngPreemptNode(ULONG NodeOrdinal, ULONG PreemptFence)
{
    ENG_ITEM *it = NULL;
    KIRQL irql;
    ULONG node = (NodeOrdinal < A650_NUM_NODES) ? NodeOrdinal : 0u;
    LIST_ENTRY toFree;

    if (g_Thread == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    InitializeListHead(&toFree);
    InterlockedExchange(&g_AbortStall, 1);
    KeAcquireSpinLock(&g_QueueLock, &irql);
    for (ULONG i = 0; i < RTL_NUMBER_OF(g_PreemptSlots); i++) {
        if (!g_PreemptSlots[i].IsStatic) {
            it = &g_PreemptSlots[i];
            it->IsStatic = TRUE;
            break;
        }
    }
    if (it != NULL) {
        /* WDDM preemption cancels all unstarted DMA packets on this node prior to
         * signaling DXGK_INTERRUPT_DMA_PREEMPTED(LastCompletedFenceId). Leaving
         * older queued packets behind would later report DMA_COMPLETED for fences
         * dxgmms2 already preempted/re-submitted -> BugCheck 0x119(1). */
        PurgeNodeNonPreemptLocked(node, &toFree);
        it->NodeOrdinal = node;
        it->Fence = PreemptFence;
        it->Bytes = 0;
        it->Prio = 0u;
        it->IsPaging = TRUE;
        it->IsPreempt = TRUE;
        InsertTailList(&g_NodeQueues[node], &it->Link);
        g_NodeHighPrioCount[node]++;
        InterlockedIncrement(&g_QueueDepth);
        InterlockedIncrement(&g_RealWorkPending);
        KeSetEvent(&g_PerfWake, IO_NO_INCREMENT, FALSE);
        KeReleaseSpinLock(&g_QueueLock, irql);
        FreePurgedList(&toFree);
        KeSetEvent(&g_Kick, IO_NO_INCREMENT, FALSE);
        return STATUS_SUCCESS;
    }
    KeReleaseSpinLock(&g_QueueLock, irql);

    it = (ENG_ITEM *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*it), A650_POOL_TAG);
    if (it == NULL) {
        return STATUS_NO_MEMORY;
    }
    it->NodeOrdinal = node;
    it->Fence = PreemptFence;
    it->Bytes = 0;
    it->Prio = 0u;
    it->IsPaging = TRUE;
    it->IsPreempt = TRUE;
    it->IsStatic = FALSE;
    KeAcquireSpinLock(&g_QueueLock, &irql);
    PurgeNodeNonPreemptLocked(node, &toFree);
    InsertTailList(&g_NodeQueues[node], &it->Link);
    g_NodeHighPrioCount[node]++;
    InterlockedIncrement(&g_QueueDepth);
    InterlockedIncrement(&g_RealWorkPending);
    KeSetEvent(&g_PerfWake, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&g_QueueLock, irql);
    FreePurgedList(&toFree);
    KeSetEvent(&g_Kick, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

VOID EngPurgeNode(ULONG NodeOrdinal)
{
    KIRQL irql;
    LIST_ENTRY toFree;

    if (g_Thread == NULL) {
        return;
    }
    InitializeListHead(&toFree);
    InterlockedExchange(&g_AbortStall, 1);
    KeAcquireSpinLock(&g_QueueLock, &irql);
    if (NodeOrdinal < A650_NUM_NODES) {
        PurgeNodeNonPreemptLocked(NodeOrdinal, &toFree);
    } else {
        for (ULONG n = 0; n < A650_NUM_NODES; n++) {
            PurgeNodeNonPreemptLocked(n, &toFree);
        }
    }
    KeReleaseSpinLock(&g_QueueLock, irql);
    FreePurgedList(&toFree);
}

VOID EngKickScanout(VOID)
{
    if (g_Thread != NULL) {
        InterlockedExchange(&g_ScanKick, 1);
        KeSetEvent(&g_PerfWake, IO_NO_INCREMENT, FALSE);
        KeSetEvent(&g_Kick, IO_NO_INCREMENT, FALSE);
    }
}

VOID EngNotifyFState(UINT FState)
{
    if (g_Thread != NULL) {
        InterlockedExchange(&g_FStatePending, (LONG)FState);
        KeSetEvent(&g_Kick, IO_NO_INCREMENT, FALSE);
    }
}
