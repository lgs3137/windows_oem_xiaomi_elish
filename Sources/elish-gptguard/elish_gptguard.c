/* SPDX-License-Identifier: AGPL-3.0-or-later
 * elish disk filter. Derived from SharkyWoA GptGuard; see NOTICE.md.
 * Native WDK structures replace private kernel ABI copies.
 */
#include <ntddk.h>
#include <ntdddisk.h>
#include <ntddstor.h>
#include <wdmsec.h>
#include <stdint.h>
#include "elish_gpt_core.h"
#define GPTG_POOL_TAG 'GtpE'
#define GPTG_MAGIC_CDO 0x43444F47UL
#define GPTG_MAGIC_FIDO 0x4649444FUL
#define GPTG_MAX_SHADOW_BYTES (16U * 1024U * 1024U)

static void zero_mem(void *p, size_t n) {
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; i++) b[i] = 0;
}

/* ---- Device Extensions & Global Telemetry ---- */
typedef struct _GPT_COMMON_EXT {
    uint32_t magic;
} GPT_COMMON_EXT;

typedef struct _GPT_CDO_EXT {
    uint32_t magic; /* GPTG_MAGIC_CDO */
} GPT_CDO_EXT;

typedef struct _GPT_FIDO_EXT {
    uint32_t        magic;          /* GPTG_MAGIC_FIDO */
    uint32_t        slot_idx;       /* 0..GPTGUARD_MAX_DISKS-1 or UINT32_MAX */
    PDEVICE_OBJECT  self;
    PDEVICE_OBJECT  pdo;
    PDEVICE_OBJECT  lower_dev;
    IO_REMOVE_LOCK  rem_lock;
    KEVENT          usage_lock;     /* SynchronizationEvent, PASSIVE_LEVEL */
    ULONGLONG       cache_lock;     /* KSPIN_LOCK for cache + counters */
    uint32_t        is_ufs_4k;      /* atomic: 1 iff BusTypeUfs && BPS==4096 */
    uint32_t        bus_type;
    uint32_t        bytes_per_sector;
    uint32_t        paging_count;
    uint32_t        hiber_count;
    uint32_t        dump_count;
    GPT_GUARD_CACHE cache;          /* 16 KiB NonPagedPoolNx LBA 2..5 cache */
} GPT_FIDO_EXT;

typedef struct _GPT_WRITE_CTX {
    GPT_FIDO_EXT *ext;
    PMDL          orig_mdl;
    PMDL          shadow_mdl;
    PVOID         orig_sysbuf;
    uint8_t      *shadow_buf;
    uint64_t      old_pelba;
    uint32_t      new_hcrc;
    BOOLEAN       use_mdl;
} GPT_WRITE_CTX;

static PDEVICE_OBJECT     g_Cdo = NULL;
static UNICODE_STRING     g_CdoName;
static UNICODE_STRING     g_CdoSymLink;
static BOOLEAN            g_CdoSymCreated = FALSE;

static ULONGLONG          g_StatLock = 0ULL;
static GPTGUARD_DISK_STAT g_DiskStats[GPTGUARD_MAX_DISKS];
static uint32_t           g_TotalBootHeals = 0U;
static uint32_t           g_TotalIntercepts = 0U;
static uint32_t           g_TotalLba1Writes = 0U;
static uint32_t           g_TotalFailOpen = 0U;

static uint32_t alloc_stat_slot(uint32_t dev_flags) {
    KIRQL old_irql = KeAcquireSpinLockRaiseToDpc(&g_StatLock);
    uint32_t chosen = 0xFFFFFFFFU;
    for (uint32_t i = 0; i < GPTGUARD_MAX_DISKS; i++) {
        if (!g_DiskStats[i].active) {
            zero_mem(&g_DiskStats[i], sizeof(g_DiskStats[i]));
            g_DiskStats[i].active = 1U;
            g_DiskStats[i].device_flags = dev_flags;
            chosen = i;
            break;
        }
    }
    KeReleaseSpinLock(&g_StatLock, old_irql);
    return chosen;
}

static void free_stat_slot(uint32_t slot) {
    if (slot >= GPTGUARD_MAX_DISKS) return;
    KIRQL old_irql = KeAcquireSpinLockRaiseToDpc(&g_StatLock);
    g_DiskStats[slot].active = 0U;
    KeReleaseSpinLock(&g_StatLock, old_irql);
}

/* ---- Synchronous IRP helpers (PASSIVE_LEVEL only) ---- */
static NTSTATUS GptSyncCompletion(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Ctx) {
    (void)Dev;
    (void)Irp;
    KeSetEvent((PKEVENT)Ctx, 0, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS GptForwardIrpSync(PDEVICE_OBJECT Lower, PIRP Irp) {
    KEVENT ev;
    KeInitializeEvent(&ev, 0 /*NotificationEvent*/, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, GptSyncCompletion, &ev, TRUE, TRUE, TRUE);
    NTSTATUS st = IofCallDriver(Lower, Irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, 0 /*Executive*/, 0 /*KernelMode*/, FALSE, NULL);
        st = Irp->IoStatus.Status;
    }
    return st;
}

static NTSTATUS GptSendIoctlSync(
    PDEVICE_OBJECT Lower, ULONG Ioctl,
    PVOID InBuf, ULONG InLen, PVOID OutBuf, ULONG OutLen)
{
    KEVENT ev;
    IO_STATUS_BLOCK iosb;
    zero_mem(&iosb, sizeof(iosb));
    KeInitializeEvent(&ev, 0 /*NotificationEvent*/, FALSE);
    PIRP irp = IoBuildDeviceIoControlRequest(
        Ioctl, Lower, InBuf, InLen, OutBuf, OutLen, FALSE, &ev, &iosb);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = IofCallDriver(Lower, irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, 0, 0, FALSE, NULL);
        st = iosb.Status;
    }
    return st;
}

static NTSTATUS GptSendFsdSync(
    PDEVICE_OBJECT Lower, ULONG MajorFunc,
    PVOID Buf, ULONG Len, uint64_t ByteOffset)
{
    KEVENT ev;
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER off;
    zero_mem(&iosb, sizeof(iosb));
    off.QuadPart = (LONGLONG)ByteOffset;
    KeInitializeEvent(&ev, 0 /*NotificationEvent*/, FALSE);
    PIRP irp = IoBuildSynchronousFsdRequest(MajorFunc, Lower, Buf, Len, &off, &ev, &iosb);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = IofCallDriver(Lower, irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, 0, 0, FALSE, NULL);
        st = iosb.Status;
    }
    if (NT_SUCCESS(st) && iosb.Information < (ULONG_PTR)Len) {
        return STATUS_UNSUCCESSFUL;
    }
    return st;
}

/*
 * Probe lower disk at PASSIVE_LEVEL after IRP_MN_START_DEVICE completes:
 *   1. Check BusType == BusTypeUfs (19) and BytesPerSector == 4096.
 *   2. If matched, read LBA 0..5 (24 KiB) to initialize LBA 2..5 cache and
 *      validate the primary header and partition array, without writing storage.
 * Fail-open: any probe/read error leaves the disk in safe passthrough mode.
 */
static void GptProbeAndInitUfsDisk(GPT_FIDO_EXT *ext) {
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;

    typedef struct _PROBE_BUF {
        STORAGE_PROPERTY_QUERY query;
        DISK_GEOMETRY          geom;
        uint8_t                desc_raw[512];
    } PROBE_BUF;

    PROBE_BUF *pb = (PROBE_BUF *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(PROBE_BUF), GPTG_POOL_TAG);
    if (!pb) return;
    zero_mem(pb, sizeof(*pb));

    uint32_t bus_type = 0U;
    uint32_t bps = 0U;

    pb->query.PropertyId = 0U; /* StorageDeviceProperty */
    pb->query.QueryType  = 0U; /* PropertyStandardQuery */
    if (NT_SUCCESS(GptSendIoctlSync(
            ext->lower_dev, IOCTL_STORAGE_QUERY_PROPERTY,
            &pb->query, sizeof(pb->query), pb->desc_raw, sizeof(pb->desc_raw)))) {
        const STORAGE_DEVICE_DESCRIPTOR *sdd = (const STORAGE_DEVICE_DESCRIPTOR *)pb->desc_raw;
        if (sdd->Size >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
            bus_type = sdd->BusType;
        }
    }

    if (NT_SUCCESS(GptSendIoctlSync(
            ext->lower_dev, IOCTL_DISK_GET_DRIVE_GEOMETRY,
            NULL, 0U, &pb->geom, sizeof(pb->geom)))) {
        bps = pb->geom.BytesPerSector;
    }

    ExFreePoolWithTag(pb, GPTG_POOL_TAG);

    ext->bus_type = bus_type;
    ext->bytes_per_sector = bps;

    uint32_t is_target = (bus_type == GPTG_BUS_TYPE_UFS && bps == GPTG_SECTOR_SIZE) ? 1U : 0U;
    uint32_t boot_healed = 0U;
    uint64_t boot_old_pelba = 0ULL;
    uint32_t boot_new_hcrc = 0U;
    uint32_t cache_valid = 0U;

    if (is_target) {
        /* Allocate page-aligned 24 KiB buffer in NonPagedPoolNx (never on stack!). */
        uint8_t *lba_buf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, GPTG_BOOT_READ_BYTES, GPTG_POOL_TAG);
        if (lba_buf) {
            if (NT_SUCCESS(GptSendFsdSync(ext->lower_dev, IRP_MJ_READ, lba_buf, GPTG_BOOT_READ_BYTES, 0ULL))) {
                KIRQL old_irql = KeAcquireSpinLockRaiseToDpc(&ext->cache_lock);
                uint32_t bytes, crc;
                uint64_t pelba;
                const uint8_t *hdr = lba_buf + GPTG_LBA1_OFFSET;
                if (gpt_guard_header_precheck(hdr, &bytes, &crc, &pelba) &&
                    pelba == GPTG_EXPECTED_PELBA &&
                    gpt_crc32_ieee(lba_buf + GPTG_LBA2_OFFSET, bytes) == crc) {
                    gpt_mem_copy(ext->cache.lba2_5, lba_buf + GPTG_LBA2_OFFSET, GPTG_CACHE_BYTES);
                    ext->cache.valid = 1U;
                    cache_valid = 1U;
                }
                KeReleaseSpinLock(&ext->cache_lock, old_irql);
            }
            ExFreePoolWithTag(lba_buf, GPTG_POOL_TAG);
        }
        /* Publish target mode after cache initialization */
        InterlockedExchange((volatile LONG *)&ext->is_ufs_4k, cache_valid ? 1 : 0);
    } else {
        InterlockedExchange((volatile LONG *)&ext->is_ufs_4k, 0);
    }

    if (ext->slot_idx < GPTGUARD_MAX_DISKS) {
        KIRQL old_irql = KeAcquireSpinLockRaiseToDpc(&g_StatLock);
        GPTGUARD_DISK_STAT *st = &g_DiskStats[ext->slot_idx];
        st->bus_type = bus_type;
        st->bytes_per_sector = bps;
        st->is_ufs_4k = is_target && cache_valid;
        st->cache_valid = cache_valid;
        st->device_flags = ext->self->Flags;
        if (boot_healed) {
            st->boot_healed = 1U;
            st->boot_old_pelba = boot_old_pelba;
            st->last_new_hcrc = boot_new_hcrc;
        }
        KeReleaseSpinLock(&g_StatLock, old_irql);
    }
}

/* ---- Control Device Object (CDO) Dispatch ---- */
static NTSTATUS GptGuardCdoDispatch(PDEVICE_OBJECT Dev, PIRP Irp) {
    (void)Dev;
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS st = STATUS_SUCCESS;
    ULONG_PTR info = 0;

    if (sl->MajorFunction == IRP_MJ_CREATE ||
        sl->MajorFunction == IRP_MJ_CLOSE  ||
        sl->MajorFunction == IRP_MJ_CLEANUP) {
        st = STATUS_SUCCESS;
    } else if (sl->MajorFunction == IRP_MJ_DEVICE_CONTROL) {
        ULONG code    = sl->Parameters.DeviceIoControl.IoControlCode;
        ULONG out_len = sl->Parameters.DeviceIoControl.OutputBufferLength;
        if (code == IOCTL_GPTGUARD_GET_STATUS) {
            if (out_len < sizeof(GPTGUARD_STATUS_OUT) || !Irp->AssociatedIrp.SystemBuffer) {
                st = STATUS_BUFFER_TOO_SMALL;
            } else {
                GPTGUARD_STATUS_OUT *o = (GPTGUARD_STATUS_OUT *)Irp->AssociatedIrp.SystemBuffer;
                zero_mem(o, sizeof(*o));
                o->version          = GPTGUARD_STATUS_VERSION;
                o->boot_heals       = 0;
                o->total_intercepts = InterlockedCompareExchange((volatile LONG *)&g_TotalIntercepts, 0, 0);
                o->lba1_writes_seen = InterlockedCompareExchange((volatile LONG *)&g_TotalLba1Writes, 0, 0);
                o->fail_open_events = InterlockedCompareExchange((volatile LONG *)&g_TotalFailOpen, 0, 0);

                KIRQL old_irql = KeAcquireSpinLockRaiseToDpc(&g_StatLock);
                for (uint32_t i = 0; i < GPTGUARD_MAX_DISKS; i++) {
                    o->disks[i] = g_DiskStats[i];
                    if (g_DiskStats[i].active) {
                        o->attached_disks++;
                        if (g_DiskStats[i].is_ufs_4k) o->ufs_4k_disks++;
                        else o->passthrough_disks++;
                    }
                }
                KeReleaseSpinLock(&g_StatLock, old_irql);
                info = sizeof(GPTGUARD_STATUS_OUT);
                st = STATUS_SUCCESS;
            }
        } else {
            st = STATUS_INVALID_DEVICE_REQUEST;
        }
    } else {
        st = STATUS_INVALID_DEVICE_REQUEST;
    }

    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = info;
    IofCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

static NTSTATUS GptPassCompletion(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Context) {
    GPT_FIDO_EXT *ext = (GPT_FIDO_EXT *)Context;
    (void)Dev;
    if (Irp->PendingReturned) IoMarkIrpPending(Irp);
    IoReleaseRemoveLock(&ext->rem_lock, Irp);
    return STATUS_CONTINUE_COMPLETION;
}
static NTSTATUS GptForwardLocked(GPT_FIDO_EXT *ext, PIRP Irp, BOOLEAN power) {
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, GptPassCompletion, ext, TRUE, TRUE, TRUE);
    return power ? PoCallDriver(ext->lower_dev, Irp) : IoCallDriver(ext->lower_dev, Irp);
}

/* ---- IRP_MJ_WRITE Intercept & Shadow-Buffer Completion ---- */
static NTSTATUS GptGuardWriteCompletion(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Context) {
    (void)Dev;
    if (Irp->PendingReturned) {
        IoMarkIrpPending(Irp);
    }

    GPT_WRITE_CTX *ctx = (GPT_WRITE_CTX *)Context;
    GPT_FIDO_EXT *ext = ctx->ext;

    /* Restore caller's original buffer descriptor before upper drivers inspect the IRP */
    if (ctx->use_mdl) {
        Irp->MdlAddress = ctx->orig_mdl;
    } else {
        Irp->AssociatedIrp.SystemBuffer = ctx->orig_sysbuf;
    }

    if (ctx->shadow_mdl) IoFreeMdl(ctx->shadow_mdl);
    if (ctx->shadow_buf) ExFreePoolWithTag(ctx->shadow_buf, GPTG_POOL_TAG);

    uint64_t old_pelba = ctx->old_pelba;
    uint32_t new_hcrc  = ctx->new_hcrc;
    ExFreePoolWithTag(ctx, GPTG_POOL_TAG);

    InterlockedIncrement((volatile LONG *)&g_TotalIntercepts);
    if (ext->slot_idx < GPTGUARD_MAX_DISKS) {
        KIRQL old_irql = KeAcquireSpinLockRaiseToDpc(&g_StatLock);
        g_DiskStats[ext->slot_idx].intercept_count++;
        g_DiskStats[ext->slot_idx].last_old_pelba = old_pelba;
        g_DiskStats[ext->slot_idx].last_new_hcrc  = new_hcrc;
        KeReleaseSpinLock(&g_StatLock, old_irql);
    }

    IoReleaseRemoveLockEx(&ext->rem_lock, Irp, sizeof(IO_REMOVE_LOCK));
    return STATUS_CONTINUE_COMPLETION;
}

static NTSTATUS GptGuardWrite(PDEVICE_OBJECT Dev, PIRP Irp) {
    GPT_COMMON_EXT *cext = (GPT_COMMON_EXT *)Dev->DeviceExtension;
    if (cext->magic == GPTG_MAGIC_CDO) {
        return GptGuardCdoDispatch(Dev, Irp);
    }

    GPT_FIDO_EXT *ext = (GPT_FIDO_EXT *)Dev->DeviceExtension;
    NTSTATUS rlst = IoAcquireRemoveLockEx(&ext->rem_lock, Irp, "", 0, sizeof(IO_REMOVE_LOCK));
    if (!NT_SUCCESS(rlst)) {
        Irp->IoStatus.Status = rlst;
        Irp->IoStatus.Information = 0;
        IofCompleteRequest(Irp, IO_NO_INCREMENT);
        return rlst;
    }

    /* Fast path 1: non-UFS / non-4K disks */
    if (!InterlockedCompareExchange((volatile LONG *)&ext->is_ufs_4k, 0, 0)) {
        return GptForwardLocked(ext, Irp, FALSE);
    }

    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    ULONG len = sl->Parameters.Write.Length;
    LONGLONG signed_off = sl->Parameters.Write.ByteOffset.QuadPart;

    /* Fast path 2: writes outside [4096, 24576) (LBA 1..5) */
    if (len == 0U || signed_off < 0 ||
        !gpt_guard_range_overlaps((uint64_t)signed_off, len, GPTG_LBA1_OFFSET, GPTG_LBA5_END)) {
        return GptForwardLocked(ext, Irp, FALSE);
    }

    uint64_t byte_off = (uint64_t)signed_off;
    const uint8_t *buf = NULL;
    BOOLEAN use_mdl = FALSE;

    if (Irp->MdlAddress) {
        /* Fail-open on chained MDLs or short MDLs */
        if (Irp->MdlAddress->Next == NULL && Irp->MdlAddress->ByteCount >= len) {
            buf = (const uint8_t *)MmGetSystemAddressForMdlSafe(
                Irp->MdlAddress, NormalPagePriority | MdlMappingNoExecute);
            use_mdl = TRUE;
        }
    } else if (Irp->AssociatedIrp.SystemBuffer) {
        buf = (const uint8_t *)Irp->AssociatedIrp.SystemBuffer;
        use_mdl = FALSE;
    }

    if (!buf) {
        /* An unmappable table write may still commit below us. Drop old data. */
        if (gpt_guard_range_overlaps(byte_off, len, GPTG_LBA2_OFFSET, GPTG_LBA5_END)) {
            KIRQL old_irql = KeAcquireSpinLockRaiseToDpc(&ext->cache_lock);
            ext->cache.valid = 0U;
            KeReleaseSpinLock(&ext->cache_lock, old_irql);
            if (ext->slot_idx < GPTGUARD_MAX_DISKS) {
                old_irql = KeAcquireSpinLockRaiseToDpc(&g_StatLock);
                g_DiskStats[ext->slot_idx].cache_valid = 0U;
                KeReleaseSpinLock(&g_StatLock, old_irql);
            }
        }
        InterlockedIncrement((volatile LONG *)&g_TotalFailOpen);
        return GptForwardLocked(ext, Irp, FALSE);
    }

    int touches_lba1  = gpt_guard_range_overlaps(byte_off, len, GPTG_LBA1_OFFSET, GPTG_LBA1_END);
    int touches_lba25 = gpt_guard_range_overlaps(byte_off, len, GPTG_LBA2_OFFSET, GPTG_LBA5_END);

    if (touches_lba1) {
        InterlockedIncrement((volatile LONG *)&g_TotalLba1Writes);
        if (ext->slot_idx < GPTGUARD_MAX_DISKS) {
            KIRQL sirql = KeAcquireSpinLockRaiseToDpc(&g_StatLock);
            g_DiskStats[ext->slot_idx].lba1_writes_seen++;
            KeReleaseSpinLock(&g_StatLock, sirql);
        }
    }

    /* O(1) fast pre-check before touching spinlock or computing CRC32 */
    uint32_t arr_bytes = 0U, pecrc = 0U;
    uint64_t old_pelba = 0ULL;
    int suspect = touches_lba1 && gpt_guard_write_has_suspect_lba1(
        byte_off, buf, len, &arr_bytes, &pecrc, &old_pelba);

    int should_patch = 0;
    if (suspect || touches_lba25) {
        KIRQL old_irql = KeAcquireSpinLockRaiseToDpc(&ext->cache_lock);
        if (suspect) {
            should_patch = gpt_guard_verify_crc_for_write(
                &ext->cache, byte_off, buf, len, arr_bytes, pecrc);
        }
        int cache_updated = 0;
        if (touches_lba25) {
            ext->cache.valid = 0U; /* table writes may fail or be reordered */
            cache_updated = 1;
        }
        uint32_t cvalid = ext->cache.valid;
        KeReleaseSpinLock(&ext->cache_lock, old_irql);

        if (cache_updated && ext->slot_idx < GPTGUARD_MAX_DISKS) {
            KIRQL sirql = KeAcquireSpinLockRaiseToDpc(&g_StatLock);
            g_DiskStats[ext->slot_idx].lba2_5_updates++;
            g_DiskStats[ext->slot_idx].cache_valid = cvalid;
            KeReleaseSpinLock(&g_StatLock, sirql);
        }
    }

    if (should_patch && len <= GPTG_MAX_SHADOW_BYTES) {
        GPT_WRITE_CTX *ctx = (GPT_WRITE_CTX *)ExAllocatePool2(
            POOL_FLAG_NON_PAGED, sizeof(GPT_WRITE_CTX), GPTG_POOL_TAG);
        uint8_t *shadow_buf = ctx ? (uint8_t *)ExAllocatePool2(
            POOL_FLAG_NON_PAGED, (SIZE_T)len, GPTG_POOL_TAG) : NULL;
        PMDL shadow_mdl = NULL;
        if (ctx && shadow_buf && use_mdl) {
            shadow_mdl = IoAllocateMdl(shadow_buf, len, FALSE, FALSE, NULL);
            if (shadow_mdl) {
                MmBuildMdlForNonPagedPool(shadow_mdl);
            }
        }

        if (ctx && shadow_buf && (!use_mdl || shadow_mdl)) {
            gpt_mem_copy(shadow_buf, buf, (size_t)len);
            uint32_t new_hcrc = 0U;
            if (gpt_guard_apply_patch_to_shadow(shadow_buf, byte_off, len, &new_hcrc)) {
                ctx->ext         = ext;
                ctx->orig_mdl    = Irp->MdlAddress;
                ctx->shadow_mdl  = shadow_mdl;
                ctx->orig_sysbuf = Irp->AssociatedIrp.SystemBuffer;
                ctx->shadow_buf  = shadow_buf;
                ctx->old_pelba   = old_pelba;
                ctx->new_hcrc    = new_hcrc;
                ctx->use_mdl     = use_mdl;

                if (use_mdl) {
                    Irp->MdlAddress = shadow_mdl;
                } else {
                    Irp->AssociatedIrp.SystemBuffer = shadow_buf;
                }

                IoCopyCurrentIrpStackLocationToNext(Irp);
                IoSetCompletionRoutine(Irp, GptGuardWriteCompletion, ctx, TRUE, TRUE, TRUE);
                /* Remove lock is released inside GptGuardWriteCompletion */
                return IofCallDriver(ext->lower_dev, Irp);
            }
        }

        /* Allocation or patch setup failed: fail-open cleanly */
        if (shadow_mdl) IoFreeMdl(shadow_mdl);
        if (shadow_buf) ExFreePoolWithTag(shadow_buf, GPTG_POOL_TAG);
        if (ctx)        ExFreePoolWithTag(ctx, GPTG_POOL_TAG);
        InterlockedIncrement((volatile LONG *)&g_TotalFailOpen);
    }

    return GptForwardLocked(ext, Irp, FALSE);
}

/* ---- PnP, Power, Default Passthrough, AddDevice, DriverEntry ---- */
static NTSTATUS GptGuardPnp(PDEVICE_OBJECT Dev, PIRP Irp) {
    GPT_COMMON_EXT *cext = (GPT_COMMON_EXT *)Dev->DeviceExtension;
    if (cext->magic == GPTG_MAGIC_CDO) {
        return GptGuardCdoDispatch(Dev, Irp);
    }

    GPT_FIDO_EXT *ext = (GPT_FIDO_EXT *)Dev->DeviceExtension;
    NTSTATUS rlst = IoAcquireRemoveLockEx(&ext->rem_lock, Irp, "", 0, sizeof(IO_REMOVE_LOCK));
    if (!NT_SUCCESS(rlst)) {
        Irp->IoStatus.Status = rlst;
        Irp->IoStatus.Information = 0;
        IofCompleteRequest(Irp, IO_NO_INCREMENT);
        return rlst;
    }

    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    UCHAR minor = sl->MinorFunction;

    if (minor == IRP_MN_START_DEVICE) {
        NTSTATUS st = GptForwardIrpSync(ext->lower_dev, Irp);
        if (NT_SUCCESS(st)) {
            GptProbeAndInitUfsDisk(ext);
        }
        Irp->IoStatus.Status = st;
        IofCompleteRequest(Irp, IO_NO_INCREMENT);
        IoReleaseRemoveLockEx(&ext->rem_lock, Irp, sizeof(IO_REMOVE_LOCK));
        return st;
    }

    if (minor == IRP_MN_DEVICE_USAGE_NOTIFICATION) {
        BOOLEAN in_path = sl->Parameters.UsageNotification.InPath;
        ULONG utype = sl->Parameters.UsageNotification.Type;
        BOOLEAN cleared_pagable = FALSE;

        KeWaitForSingleObject(&ext->usage_lock, 0, 0, FALSE, NULL);
        if (in_path && (Dev->Flags & DO_POWER_PAGABLE)) {
            Dev->Flags &= ~DO_POWER_PAGABLE;
            cleared_pagable = TRUE;
        }

        NTSTATUS st = GptForwardIrpSync(ext->lower_dev, Irp);
        if (NT_SUCCESS(st)) {
            uint32_t *cnt = NULL;
            if (utype == DeviceUsageTypePaging)      cnt = &ext->paging_count;
            else if (utype == DeviceUsageTypeHibernation) cnt = &ext->hiber_count;
            else if (utype == DeviceUsageTypeDumpFile)    cnt = &ext->dump_count;
            if (cnt) {
                if (in_path) (*cnt)++;
                else if (*cnt > 0U) (*cnt)--;
            }

            if (!in_path) {
                if (ext->paging_count == 0U && ext->hiber_count == 0U && ext->dump_count == 0U &&
                    (ext->lower_dev->Flags & DO_POWER_PAGABLE)) {
                    Dev->Flags |= DO_POWER_PAGABLE;
                }
            } else {
                if ((ext->lower_dev->Flags & DO_POWER_PAGABLE) == 0U) {
                    Dev->Flags &= ~DO_POWER_PAGABLE;
                }
            }

            if (ext->slot_idx < GPTGUARD_MAX_DISKS) {
                KIRQL sirql = KeAcquireSpinLockRaiseToDpc(&g_StatLock);
                g_DiskStats[ext->slot_idx].usage_paging = ext->paging_count;
                g_DiskStats[ext->slot_idx].usage_hiber  = ext->hiber_count;
                g_DiskStats[ext->slot_idx].usage_dump   = ext->dump_count;
                g_DiskStats[ext->slot_idx].device_flags = Dev->Flags;
                KeReleaseSpinLock(&g_StatLock, sirql);
            }
        } else if (cleared_pagable) {
            Dev->Flags |= DO_POWER_PAGABLE;
        }
        KeSetEvent(&ext->usage_lock, 0, FALSE);

        Irp->IoStatus.Status = st;
        IofCompleteRequest(Irp, IO_NO_INCREMENT);
        IoReleaseRemoveLockEx(&ext->rem_lock, Irp, sizeof(IO_REMOVE_LOCK));
        return st;
    }

    if (minor == IRP_MN_SURPRISE_REMOVAL) {
        InterlockedExchange((volatile LONG *)&ext->is_ufs_4k, 0);
        return GptForwardLocked(ext, Irp, FALSE);
    }

    if (minor == IRP_MN_REMOVE_DEVICE) {
        InterlockedExchange((volatile LONG *)&ext->is_ufs_4k, 0);
        /* Waits for all in-flight I/Os (including shadow-buffer completions) to finish */
        IoReleaseRemoveLockAndWaitEx(&ext->rem_lock, Irp, sizeof(IO_REMOVE_LOCK));
        PDEVICE_OBJECT lower = ext->lower_dev;
        free_stat_slot(ext->slot_idx);
        IoSkipCurrentIrpStackLocation(Irp);
        NTSTATUS st = IofCallDriver(lower, Irp);
        IoDetachDevice(lower);
        IoDeleteDevice(Dev);
        return st;
    }

    return GptForwardLocked(ext, Irp, FALSE);
}

static NTSTATUS GptGuardPower(PDEVICE_OBJECT Dev, PIRP Irp) {
    GPT_COMMON_EXT *cext = (GPT_COMMON_EXT *)Dev->DeviceExtension;
    if (cext->magic == GPTG_MAGIC_CDO) {
        PoStartNextPowerIrp(Irp);
        return GptGuardCdoDispatch(Dev, Irp);
    }

    GPT_FIDO_EXT *ext = (GPT_FIDO_EXT *)Dev->DeviceExtension;
    NTSTATUS rlst = IoAcquireRemoveLockEx(&ext->rem_lock, Irp, "", 0, sizeof(IO_REMOVE_LOCK));
    if (!NT_SUCCESS(rlst)) {
        PoStartNextPowerIrp(Irp);
        Irp->IoStatus.Status = rlst;
        Irp->IoStatus.Information = 0;
        IofCompleteRequest(Irp, IO_NO_INCREMENT);
        return rlst;
    }

    PoStartNextPowerIrp(Irp);
    return GptForwardLocked(ext, Irp, TRUE);
}

static NTSTATUS GptGuardPassThrough(PDEVICE_OBJECT Dev, PIRP Irp) {
    GPT_COMMON_EXT *cext = (GPT_COMMON_EXT *)Dev->DeviceExtension;
    if (cext->magic == GPTG_MAGIC_CDO) {
        return GptGuardCdoDispatch(Dev, Irp);
    }

    GPT_FIDO_EXT *ext = (GPT_FIDO_EXT *)Dev->DeviceExtension;
    NTSTATUS rlst = IoAcquireRemoveLockEx(&ext->rem_lock, Irp, "", 0, sizeof(IO_REMOVE_LOCK));
    if (!NT_SUCCESS(rlst)) {
        Irp->IoStatus.Status = rlst;
        Irp->IoStatus.Information = 0;
        IofCompleteRequest(Irp, IO_NO_INCREMENT);
        return rlst;
    }

    return GptForwardLocked(ext, Irp, FALSE);
}

static NTSTATUS GptGuardAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT PhysicalDeviceObject) {
    PDEVICE_OBJECT fido = NULL;
    NTSTATUS st = IoCreateDevice(
        DriverObject, sizeof(GPT_FIDO_EXT), NULL,
        FILE_DEVICE_DISK, FILE_DEVICE_SECURE_OPEN, FALSE, &fido);
    if (!NT_SUCCESS(st)) return st;

    GPT_FIDO_EXT *ext = (GPT_FIDO_EXT *)fido->DeviceExtension;
    zero_mem(ext, sizeof(*ext));
    ext->magic = GPTG_MAGIC_FIDO;
    ext->self  = fido;
    ext->pdo   = PhysicalDeviceObject;

    PDEVICE_OBJECT lower = IoAttachDeviceToDeviceStack(fido, PhysicalDeviceObject);
    if (!lower) {
        IoDeleteDevice(fido);
        return STATUS_UNSUCCESSFUL;
    }
    ext->lower_dev = lower;

    /* Inherit buffering and power-pageable flags & removable characteristic from lower disk device */
    fido->Flags |= (lower->Flags & (DO_DIRECT_IO | DO_BUFFERED_IO | DO_POWER_PAGABLE));
    fido->Characteristics |= (lower->Characteristics & FILE_REMOVABLE_MEDIA);

    IoInitializeRemoveLockEx(&ext->rem_lock, GPTG_POOL_TAG, 0, 0, sizeof(IO_REMOVE_LOCK));
    KeInitializeSpinLock(&ext->cache_lock);
    KeInitializeEvent(&ext->usage_lock, 1 /*SynchronizationEvent*/, TRUE);
    ext->slot_idx = alloc_stat_slot(fido->Flags);

    fido->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID GptGuardUnload(PDRIVER_OBJECT DriverObject) {
    (void)DriverObject;
    if (g_CdoSymCreated) {
        IoDeleteSymbolicLink(&g_CdoSymLink);
        g_CdoSymCreated = FALSE;
    }
    if (g_Cdo) {
        IoDeleteDevice(g_Cdo);
        g_Cdo = NULL;
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    (void)RegistryPath;
    KeInitializeSpinLock(&g_StatLock);
    zero_mem(g_DiskStats, sizeof(g_DiskStats));

    DriverObject->DriverUnload = GptGuardUnload;
    DriverObject->DriverExtension->AddDevice = GptGuardAddDevice;

    for (ULONG i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) {
        DriverObject->MajorFunction[i] = GptGuardPassThrough;
    }
    DriverObject->MajorFunction[IRP_MJ_WRITE] = GptGuardWrite;
    DriverObject->MajorFunction[IRP_MJ_PNP]   = GptGuardPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER] = GptGuardPower;

    /* Create optional read-only Control Device Object for diagnostics; never fail DriverEntry if unavailable */
    RtlInitUnicodeString(&g_CdoName, L"\\Device\\elish-gptguard");
    RtlInitUnicodeString(&g_CdoSymLink, L"\\DosDevices\\elish-gptguard");
    PDEVICE_OBJECT cdo = NULL;
    UNICODE_STRING sddl;
    static const GUID cdoClass = {0x4e408250,0xe115,0x4b0c,{0x89,0x57,0xc6,0x31,0x0b,0x61,0x01,0x16}};
    RtlInitUnicodeString(&sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    if (NT_SUCCESS(IoCreateDeviceSecure(
            DriverObject, sizeof(GPT_CDO_EXT), &g_CdoName,
            FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &sddl, &cdoClass, &cdo))) {
        GPT_CDO_EXT *cext = (GPT_CDO_EXT *)cdo->DeviceExtension;
        cext->magic = GPTG_MAGIC_CDO;
        cdo->Flags |= DO_BUFFERED_IO;
        if (NT_SUCCESS(IoCreateSymbolicLink(&g_CdoSymLink, &g_CdoName))) {
            g_CdoSymCreated = TRUE;
        }
        g_Cdo = cdo;
        cdo->Flags &= ~DO_DEVICE_INITIALIZING;
    }

    return STATUS_SUCCESS;
}
