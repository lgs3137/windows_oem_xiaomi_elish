/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Based on umi 3876d64 qcadsprpc. A single KMDF queue owns ACPI\QCOM2560.
 * The DSP and its DMA memory remain resident after first use until reset. */
#include "elish_sensors.h"
#include <wdf.h>
#include "npu.h"
#include "elish_ml.h"
#include "startup.h"

s32 elish_vector(const ELISH_VECTOR_INPUT *, ELISH_VECTOR_OUTPUT *);
s32 elish_reduce(const ELISH_REDUCE_INPUT *, ELISH_REDUCE_OUTPUT *);
s32 elish_matmul(const ELISH_ML_INPUT *, ELISH_ML_OUTPUT *);
static WDFWAITLOCK g_Lock;
static WDFDEVICE g_Dev;
static WDFTIMER g_Pump, g_Enumerate;
static BOOLEAN g_Quiet, g_Installing;
static ULONG g_Mode;
static u64 g_RearmAfter;
static NPU_INFO g_Info = {1};
static ELISH_ML_STATUS g_Ml = {1};

typedef struct { u32 Handle[8]; BOOLEAN Neural[8]; } FILECTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FILECTX, FileCtx)

static BOOLEAN Installing(void)
{
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    InitializeObjectAttributes(&oa, (PUNICODE_STRING)&InstallSession, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwOpenKey(&key, KEY_QUERY_VALUE, &oa);
    if (NT_SUCCESS(st)) ZwClose(key);
    return st != STATUS_OBJECT_NAME_NOT_FOUND && st != STATUS_OBJECT_PATH_NOT_FOUND;
}

static void Pump(WDFTIMER timer)
{
    WdfWaitLockAcquire(g_Lock, NULL);
    if (!g_Quiet && g_Info.State == 1) {
        elish_slpi_pump();
        cdsp_rpc_poll();
        if (g_Mode == 2 && g_RearmAfter && elish_now_us() >= g_RearmAfter) {
            g_Mode = 0;
            if (!Installing()) elish_log("elish-npu: rearm -> 0x%x\n", ArmPersistent());
        }
        WdfTimerStart(timer, WDF_REL_TIMEOUT_IN_MS(20));
    }
    WdfWaitLockRelease(g_Lock);
}

#include "compute_child.h"

static void RecordResult(s32 rc)
{
    if (rc == -4) g_Info.State = 2; /* DMA ownership is unknown until reset. */
    if (!rc && !g_RearmAfter) {
        g_RearmAfter = elish_now_us() + 60000000ull;
    }
}

static void Rx(u32 type, u32 snode, u32 sport, u32 dport, const u8 *p, u32 len)
{
    UNREFERENCED_PARAMETER(type); UNREFERENCED_PARAMETER(snode); UNREFERENCED_PARAMETER(sport);
    UNREFERENCED_PARAMETER(dport); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(len);
}

/* with g_Lock held */
static BOOLEAN Running(void)
{
    WDF_DEVICE_STATE ds;
    u64 t0 = elish_now_us();
    u32 i;
    if (g_Quiet || g_Info.State)
        return !g_Quiet && g_Info.State == 1;
    if (g_Installing || t0 < 35000000ull || Installing()) return FALSE;
    NTSTATUS st = ElishChangeDwordFile(NPU_TOKEN, MAXULONG, 0, &g_Mode);
    if (st != STATUS_SUCCESS) return FALSE;
    g_Info.State = 2;
    WDF_DEVICE_STATE_INIT(&ds); /* the DSP cannot be started twice: no removal and no update without a restart from here on */
    ds.NotDisableable = WdfTrue;
    WdfDeviceSetDeviceState(g_Dev, &ds);
    elish_slpi_set_qrtr_rx(Rx);
    elish_slpi_set_fastrpc_rx(cdsp_rpc_rx);
    if (!elish_slpi_start())
        return FALSE;
    for (i = 0; i < 300 && !elish_fastrpc_ready(); i++) {
        elish_slpi_pump();
        elish_sleep_ms(10);
    }
    if (!elish_fastrpc_ready() || !cdsp_rpc_start())
        return FALSE;
    WdfTimerStart(g_Pump, WDF_REL_TIMEOUT_IN_MS(20));
    g_Info.State = 1;
    g_Info.StartMs = (u32)((elish_now_us() - t0) / 1000);
    elish_log("npu: running after %u ms\n", g_Info.StartMs);
    return TRUE;
}

static NTSTATUS Open(FILECTX *f, const char *name, size_t len, u32 *out)
{
    u32 k;
    BOOLEAN neural=len==sizeof "hexagon_nn" && RtlEqualMemory(name,"hexagon_nn",len);
    /* Restrict module loading to the two programs shipped with this package. */
    if (!((len == sizeof "elish_npu" && RtlEqualMemory(name, "elish_npu", len)) ||
          (len == sizeof "umi_npu" && RtlEqualMemory(name, "umi_npu", len)) || neural))
        return STATUS_OBJECT_NAME_INVALID;
    for (k = 0; k < 8 && f->Handle[k]; k++)
        ;
    if (k == 8)
        return STATUS_TOO_MANY_OPENED_FILES;
    if (!Running())
        return STATUS_DEVICE_NOT_READY;
    s32 rc = cdsp_rpc_open(neural ? "hexagon_nn" : "elish_npu", &f->Handle[k]);
    if (rc == -4) g_Info.State = 2;
    if (rc || !f->Handle[k]) {
        f->Handle[k] = 0;
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    f->Neural[k]=neural;
    *out = k + 1;
    return STATUS_SUCCESS;
}

static NTSTATUS Call(FILECTX *f, const u8 *in, size_t inLen, u8 *out, size_t outLen, size_t *got, BOOLEAN extended)
{
    NPU_CALL_EX c={0};
    size_t header=extended ? sizeof(NPU_CALL_EX) : sizeof(NPU_CALL);
    size_t inNeed = header, outNeed = 8, pool = 0;
    u8 *copy;
    s32 rc;
    u32 i;
    if (inLen < header || outLen < 8)
        return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(&c, in, header);
    u32 maxArgs=extended ? NPU_ARGS_EX : NPU_ARGS;
    if (!c.Handle || c.Handle > 8 || c.Method > 127 || c.Inputs > maxArgs || c.Outputs > maxArgs - c.Inputs)
        return STATUS_INVALID_PARAMETER;
    BOOLEAN neural=f->Neural[c.Handle-1];
    if (neural && !extended) return STATUS_INVALID_DEVICE_REQUEST;
    for (i = 0; i < c.Inputs + c.Outputs; i++) {
        if ((!c.Length[i] && !neural) || c.Length[i] > NPU_POOL)
            return STATUS_INVALID_PARAMETER;
        pool += (c.Length[i] + 4095u) & ~4095u;
        if (pool > NPU_POOL) return STATUS_INVALID_BUFFER_SIZE;
        *(i < c.Inputs ? &inNeed : &outNeed) += (c.Length[i] + 7u) & ~7u;
    }
    if (inLen < inNeed || outLen < outNeed)
        return STATUS_BUFFER_TOO_SMALL;
    if (!neural) {
    if (c.Method > 2 || (c.Method == 0 && (c.Inputs != 1 || c.Outputs != 1 || c.Length[0] != 4 || c.Length[1] != 8)) ||
        (c.Method == 1 && (c.Inputs != 3 || c.Outputs != 2 || c.Length[0] != 12 || c.Length[3] != 16)) ||
        (c.Method == 2 && (c.Inputs || c.Outputs))) return STATUS_INVALID_PARAMETER;
    const u32 *args = (const u32 *)(in + header);
    if (c.Method == 0 && args[0] != 1 && args[0] != 4 && args[0] != 6) return STATUS_INVALID_PARAMETER;
    if (c.Method == 1 && (!args[0] || !args[1] || !args[2] || (args[1] & 3) ||
                          args[0] > 4096 || args[1] > 8192 || args[2] > 100000 ||
                          c.Length[1] < args[0] * args[1] || c.Length[2] < args[1] * 128 ||
                          c.Length[4] < args[0] * 512 || (u64)args[0] * args[1] * args[2] > 1073741824ull)) return STATUS_INVALID_PARAMETER;
    }
    if (g_Quiet || g_Info.State != 1 || !f->Handle[c.Handle - 1])
        return STATUS_DEVICE_NOT_READY;
    if (!(copy = ExAllocatePool2(POOL_FLAG_PAGED, outNeed, ELISH_TAG))) /* input and output share one buffer */
        return STATUS_INSUFFICIENT_RESOURCES;
    g_Info.Calls++;
    rc = cdsp_rpc_call(f->Handle[c.Handle - 1], c.Method, c.Length, c.Inputs, c.Outputs, in + header, copy + 8,neural ? 30000 : 10000);
    if (rc || (!neural && c.Method == 1)) RecordResult(rc);
    *(s32 *)copy = rc;
    *got = rc ? 8 : outNeed;
    RtlCopyMemory(out, copy, *got);
    ExFreePoolWithTag(copy, ELISH_TAG);
    return STATUS_SUCCESS;
}

static VOID OnIoctl(WDFQUEUE q, WDFREQUEST r, size_t outLen, size_t inLen, ULONG code)
{
    FILECTX *f = FileCtx(WdfRequestGetFileObject(r));
    void *in = NULL, *out = NULL;
    size_t got = 0;
    u32 h = 0;
    NTSTATUS s = STATUS_SUCCESS;
    UNREFERENCED_PARAMETER(q);
    if (inLen)
        s = WdfRequestRetrieveInputBuffer(r, 1, &in, NULL);
    if (NT_SUCCESS(s) && outLen)
        s = WdfRequestRetrieveOutputBuffer(r, 1, &out, NULL);
    if (NT_SUCCESS(s) && code == NPU_IOCTL_STATS) {
        if (inLen || outLen != sizeof(NPU_STATS)) s = STATUS_INVALID_BUFFER_SIZE;
        else {
            cdsp_stats_read(out);
            ((NPU_STATS *)out)->State = ReadULongAcquire((volatile ULONG *)&g_Info.State);
            got = sizeof(NPU_STATS);
        }
    } else if (NT_SUCCESS(s)) {
        WdfWaitLockAcquire(g_Lock, NULL);
        switch (code) {
        case ELISH_QUERY_ML:
            if (inLen || outLen != sizeof g_Ml) { s = STATUS_INVALID_BUFFER_SIZE; break; }
            g_Ml.ready = Running();
            RtlCopyMemory(out, &g_Ml, got = sizeof g_Ml);
            break;
        case ELISH_VECTOR: {
            const ELISH_VECTOR_INPUT *tile = in;
            if (WdfRequestGetRequestorMode(r) != KernelMode) { s = STATUS_ACCESS_DENIED; break; }
            if (inLen != sizeof *tile || outLen != sizeof(ELISH_VECTOR_OUTPUT)) { s = STATUS_INVALID_BUFFER_SIZE; break; }
            if (!ElishValidVector(&tile->config)) { s = STATUS_INVALID_PARAMETER; break; }
            if (!Running()) { s = STATUS_DEVICE_NOT_READY; break; }
            s32 rc = elish_vector(tile, out);
            RecordResult(rc);
            if (rc) { ++g_Ml.failed; s = STATUS_IO_DEVICE_ERROR; }
            else { ++g_Ml.completed; got = sizeof(ELISH_VECTOR_OUTPUT); }
            break;
        }
        case ELISH_REDUCE: {
            const ELISH_REDUCE_INPUT *tile = in;
            if (WdfRequestGetRequestorMode(r) != KernelMode) { s = STATUS_ACCESS_DENIED; break; }
            if (inLen != sizeof *tile || outLen != sizeof(ELISH_REDUCE_OUTPUT)) { s = STATUS_INVALID_BUFFER_SIZE; break; }
            if (!tile->rows || tile->rows > 128 || tile->fn < 7 || tile->fn > 9) { s = STATUS_INVALID_PARAMETER; break; }
            if (!Running()) { s = STATUS_DEVICE_NOT_READY; break; }
            s32 rc = elish_reduce(tile, out);
            RecordResult(rc);
            if (rc) { ++g_Ml.failed; s = STATUS_IO_DEVICE_ERROR; }
            else { ++g_Ml.completed; got = sizeof(ELISH_REDUCE_OUTPUT); }
            break;
        }
        case ELISH_MATMUL: {
            if (inLen != sizeof(ELISH_ML_INPUT) || outLen != sizeof(ELISH_ML_OUTPUT)) { s = STATUS_INVALID_BUFFER_SIZE; break; }
            if (!Running()) { s = STATUS_DEVICE_NOT_READY; break; }
            s32 rc = elish_matmul(in, out);
            RecordResult(rc);
            if (rc) { ++g_Ml.failed; s = STATUS_IO_DEVICE_ERROR; }
            else { ++g_Ml.completed; got = sizeof(ELISH_ML_OUTPUT); }
            if (rc || g_Ml.completed <= 4 || !(g_Ml.completed % 256)) elish_log("elish-npu: MatMulInteger completed=%u rc=%d\n", g_Ml.completed, rc);
            break;
        }
        case NPU_IOCTL_ENUMERATE_HVX:
            s = inLen || outLen ? STATUS_INVALID_PARAMETER : ReportComputeChild(FALSE);
            break;
        case NPU_IOCTL_INFO:
            if (outLen < sizeof g_Info) {
                s = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            RtlCopyMemory(out, &g_Info, got = sizeof g_Info);
            break;
        case NPU_IOCTL_OPEN:
            if (!in || outLen < 4) {
                s = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            if (NT_SUCCESS(s = Open(f, in, inLen, &h)))
                *(u32 *)out = h, got = 4;
            break;
        case NPU_IOCTL_CALL:
        case NPU_IOCTL_CALL_EX: s = in && out ? Call(f, in, inLen, out, outLen, &got,code==NPU_IOCTL_CALL_EX) : STATUS_BUFFER_TOO_SMALL; break;
        default: s = STATUS_INVALID_DEVICE_REQUEST;
        }
        WdfWaitLockRelease(g_Lock);
    }
    WdfRequestCompleteWithInformation(r, s, got);
}

static VOID OnCleanup(WDFFILEOBJECT o)
{
    FILECTX *f = FileCtx(o);
    WdfWaitLockAcquire(g_Lock, NULL);
    for (u32 k = 0; k < 8; k++)
        if (f->Handle[k] && g_Info.State == 1 && !g_Quiet)
            if (cdsp_rpc_close(f->Handle[k]) == -4)
                g_Info.State = 2;
    WdfWaitLockRelease(g_Lock);
}

/* power goes down (shutdown, restart): no more messages. The DSP keeps running; its firmware is loaded again at the next start. */
static NTSTATUS OnSuspend(WDFDEVICE d)
{
    UNREFERENCED_PARAMETER(d);
    WdfWaitLockAcquire(g_Lock, NULL);
    g_Quiet = TRUE;
    WdfWaitLockRelease(g_Lock);
    WdfTimerStop(g_Pump, TRUE);
    WdfTimerStop(g_Enumerate, TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS OnStart(WDFDEVICE d)
{
    UNREFERENCED_PARAMETER(d);
    WdfWaitLockAcquire(g_Lock, NULL);
    g_Quiet = FALSE;
    g_Installing = Installing();
    if (!childPresent && !g_Installing) WdfTimerStart(g_Enumerate, WDF_REL_TIMEOUT_IN_MS(15000));
    if (g_Info.State == 1) WdfTimerStart(g_Pump, WDF_REL_TIMEOUT_IN_MS(20));

    elish_log("elish-npu: QCOM2560 ready, install=%u memory=%u\n", g_Installing, cdsp_rpc_memory());
    WdfWaitLockRelease(g_Lock);
    return STATUS_SUCCESS;
}

static void OnUnload(WDFDRIVER driver)
{
    UNREFERENCED_PARAMETER(driver);
    elish_log_close();
}

static NTSTATUS OnAdd(WDFDRIVER drv, PWDFDEVICE_INIT in)
{
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\cdsprpc");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\Global\\cdsprpc");
    WDF_PNPPOWER_EVENT_CALLBACKS p;
    WDF_FILEOBJECT_CONFIG f;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_IO_QUEUE_CONFIG q;
    NTSTATUS s;
    UNREFERENCED_PARAMETER(drv);
    childPresent = FALSE;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&p);
    p.EvtDeviceSelfManagedIoInit = OnStart;
    p.EvtDeviceSelfManagedIoSuspend = OnSuspend;
    p.EvtDeviceSelfManagedIoRestart = OnStart;
    WdfDeviceInitSetPnpPowerEventCallbacks(in, &p);
    WDF_FILEOBJECT_CONFIG_INIT(&f, NULL, NULL, OnCleanup);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, FILECTX);
    a.ExecutionLevel = WdfExecutionLevelPassive;
    WdfDeviceInitSetFileObjectConfig(in, &f, &a);
    WdfDeviceInitSetIoType(in, WdfDeviceIoBuffered);
    if (!NT_SUCCESS(s = WdfDeviceInitAssignName(in, &name)))
        return s;
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ExecutionLevel = WdfExecutionLevelPassive;
    if (!NT_SUCCESS(s = WdfDeviceCreate(&in, &a, &g_Dev)) || !NT_SUCCESS(s = WdfDeviceCreateSymbolicLink(g_Dev, &link)))
        return s;
    /* HVX is a function of ARPC. Preserve its ACPI bus and query interface. */
    PNP_BUS_INFORMATION bus = { {0xd7b46895,0x001a,0x4942,{0x89,0x1f,0xa7,0xd4,0x66,0x10,0xa8,0x43}}, PNPBus,0 };
    WdfDeviceSetBusInformationForChildren(g_Dev,&bus);
    WDF_TIMER_CONFIG timer;
    WDF_TIMER_CONFIG_INIT(&timer, Pump);
    timer.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = g_Dev;
    a.ExecutionLevel = WdfExecutionLevelPassive;
    if (!NT_SUCCESS(s = WdfTimerCreate(&timer, &a, &g_Pump))) return s;
    WDF_TIMER_CONFIG_INIT(&timer, EnumerateTimer);
    timer.AutomaticSerialization = FALSE;
    if (!NT_SUCCESS(s = WdfTimerCreate(&timer, &a, &g_Enumerate))) return s;
    /* Only the read-only snapshot bypasses the firmware serialization lock. */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&q, WdfIoQueueDispatchParallel);
    q.EvtIoDeviceControl = OnIoctl;
    return WdfIoQueueCreate(g_Dev, &q, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING r)
{
    WDF_DRIVER_CONFIG c;
    NTSTATUS s;

    WDF_DRIVER_CONFIG_INIT(&c, OnAdd);
    c.EvtDriverUnload = OnUnload;
    if (!NT_SUCCESS(s = WdfDriverCreate(d, r, WDF_NO_OBJECT_ATTRIBUTES, &c, WDF_NO_HANDLE)) ||
        !NT_SUCCESS(s = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &g_Lock)))
        return s;
    cdsp_stats_init();
    elish_log_init();
    return STATUS_SUCCESS;
}
