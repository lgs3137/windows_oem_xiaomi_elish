// Passive AVStream worker -> exclusive KMDF camera bridge. No MMIO here.
#include "HwCapture.h"
#include <initguid.h>
#include <devpkey.h>
#include "../elish_camera_ioctl.h"
#define BRIDGE_TAG 'bClE'
#define PACKET_BYTES (sizeof(ELISHCAM_FRAME_HDR) + (ctx->rear==CAMERA_DEPTH ? ELISHCAM_DEPTH_BIN_BYTES : ctx->rear ? ELISHCAM_REAR_BYTES : ELISHCAM_BYTES))
C_ASSERT(ELISH_DEPTH_ISP_WIDTH+4<=ELISHCAM_DEPTH_BIN_WIDTH && ELISH_DEPTH_ISP_HEIGHT<=ELISHCAM_DEPTH_BIN_HEIGHT);
#define REAR_LEFT 12u
C_ASSERT(REAR_LEFT%4==0 && ELISH_REAR_ISP_WIDTH%4==0);
C_ASSERT(REAR_LEFT+ELISH_REAR_ISP_WIDTH+4<=ELISHCAM_REAR_WIDTH);
C_ASSERT(1+ELISH_REAR_ISP_HEIGHT<=ELISHCAM_REAR_HEIGHT);
C_ASSERT(ELISHCAM_REAR_STRIDE>=ELISHCAM_REAR_WIDTH*5/4);
C_ASSERT(sizeof(ELISHCAM_FRAME_HDR) == 64);
C_ASSERT(ELISHCAM_WIDTH == ELISH_FRONT_WIDTH && ELISHCAM_HEIGHT == ELISH_FRONT_HEIGHT);
C_ASSERT(ELISHCAM_WIDTH % 4 == 0 && ELISHCAM_STRIDE >= ELISHCAM_WIDTH * 5 / 4);

typedef struct {
    UCHAR rear;
    WDFWAITLOCK lock;
    WDFIOTARGET target;
    ELISHCAM_FRAME_HDR *packet;
    PUSHORT raw;
    volatile LONG focus, actual, score, cycles, phase;
    volatile LONG sequence, accepted, failures, opens, openStatus;
} CAMERA_BRIDGE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CAMERA_BRIDGE, CameraBridge)

NTSTATUS ElishCameraBackendInitialize(WDFDEVICE device, UCHAR rear)
{
    CAMERA_BRIDGE *ctx;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, CAMERA_BRIDGE);
    NTSTATUS st = WdfObjectAllocateContext(device, &attr, (PVOID *)&ctx);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    ctx->rear = rear;
    ctx->focus = -1;
    ctx->actual = 256;
    attr.ParentObject = device;
    return WdfWaitLockCreate(&attr, &ctx->lock);
}

/* KS property dispatch does not wait for CCI or the frame lock. */
LONG ElishCameraFocus(WDFDEVICE device, BOOLEAN set, LONG command, LONG *actual)
{
    CAMERA_BRIDGE *ctx=CameraBridge(device);
    if (set) InterlockedExchange(&ctx->focus,command);
    *actual=InterlockedCompareExchange(&ctx->actual,0,0);
    return InterlockedCompareExchange(&ctx->focus,0,0);
}

LONG ElishCameraFocusPhase(WDFDEVICE device)
{
    return InterlockedCompareExchange(&CameraBridge(device)->phase,0,0);
}

static VOID CloseBridge(CAMERA_BRIDGE *ctx)
{
    InterlockedExchange(&ctx->phase,0);
    if (ctx->target) {
        WdfIoTargetClose(ctx->target);
        WdfObjectDelete(ctx->target);
        ctx->target = NULL;
    }
    if (ctx->packet) ExFreePoolWithTag(ctx->packet, BRIDGE_TAG);
    if (ctx->raw) ExFreePoolWithTag(ctx->raw, BRIDGE_TAG);
    ctx->raw = NULL;
    ctx->packet = NULL;
}

static NTSTATUS OpenBridge(WDFDEVICE device, CAMERA_BRIDGE *ctx)
{
    DECLARE_CONST_UNICODE_STRING(path, L"\\Device\\ElishCam");
    WDF_IO_TARGET_OPEN_PARAMS open;
    WDFIOTARGET target;
    if (ctx->target) return STATUS_SUCCESS;
    NTSTATUS st = WdfIoTargetCreate(device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&open, &path, GENERIC_READ | GENERIC_WRITE);
    st = WdfIoTargetOpen(target, &open);
    if (!NT_SUCCESS(st)) { WdfObjectDelete(target); return st; }
    ctx->target = target;
    InterlockedIncrement(&ctx->opens);
    ctx->packet = ExAllocatePool2(POOL_FLAG_NON_PAGED, PACKET_BYTES, BRIDGE_TAG);
    ctx->raw = ExAllocatePool2(POOL_FLAG_NON_PAGED, ISP_BYTES(ctx->rear), BRIDGE_TAG);
    return ctx->packet && ctx->raw ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

// The shared ISP expects BGGR. Preserve native RAW10 for diagnostics.
static VOID Unpack(const UCHAR *src, USHORT *dst, UCHAR rear, ULONG stride)
{
    const ULONG width=ISP_WIDTH(rear), height=ISP_HEIGHT(rear);
    /* The front ISP flips both axes. Pre-rotate the rear mosaic and use
     * odd X, even Y so reversed GRBG becomes BGGR. Keep RAW10 group alignment. */
    if (rear==1) src += REAR_LEFT*5/4;
    for (ULONG y=0; y<height; ++y) {
        const UCHAR *p = src + y * stride;
        USHORT *row = dst + (rear ? height-1-y : y) * width;
        if (rear) {
            for (ULONG x=0;x<width;x+=4,p+=5) {
                USHORT *q=row+(width-4-x);
                q[3]=(USHORT)((p[1]<<2)|((p[4]>>2)&3));
                q[2]=(USHORT)((p[2]<<2)|((p[4]>>4)&3));
                q[1]=(USHORT)((p[3]<<2)|(p[4]>>6));
                q[0]=(USHORT)((p[5]<<2)|(p[9]&3));
            }
            continue;
        }
        for (ULONG x=0; x<width; x+=4, p+=5) {
            USHORT *q = row + x;
            q[0] = (USHORT)((p[0]<<2) | (p[4]&3));
            q[1] = (USHORT)((p[1]<<2) | ((p[4]>>2)&3));
            q[2] = (USHORT)((p[2]<<2) | ((p[4]>>4)&3));
            q[3] = (USHORT)((p[3]<<2) | (p[4]>>6));
        }
    }
}

NTSTATUS ElishCameraBackendCapture(WDFDEVICE device, ELISH_RAW_CONSUMER consumer, PVOID arg)
{
    CAMERA_BRIDGE *ctx = CameraBridge(device);
    WDF_MEMORY_DESCRIPTOR desc;
    ULONG_PTR bytes = 0;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !consumer) return STATUS_INVALID_DEVICE_STATE;
    WdfWaitLockAcquire(ctx->lock, NULL);
    NTSTATUS st = OpenBridge(device, ctx);
    /* The previous camera closes its exclusive handle after the idle hold,
     * sensor stop and power rollback. Wait at PASSIVE_LEVEL for a bounded time. */
    for (ULONG i=0; i<15 && (st==STATUS_SHARING_VIOLATION || st==STATUS_ACCESS_DENIED || st==STATUS_DEVICE_BUSY); ++i) {
        LARGE_INTEGER pause;
        pause.QuadPart=-300000;
        KeDelayExecutionThread(KernelMode,FALSE,&pause);
        st=OpenBridge(device,ctx);
    }
    InterlockedExchange(&ctx->openStatus,(LONG)st);
    if (NT_SUCCESS(st)) {
        ELISHCAM_FRAME_HDR *h = ctx->packet;
        WDF_MEMORY_DESCRIPTOR input;
        LONG policy=InterlockedCompareExchange(&ctx->focus,0,0);
        ULONG command=policy<0 ? ELISH_FOCUS_AUTO : (ULONG)AV_FOCUS_VALUE(policy);
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input,&command,sizeof(command));
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&desc, h, PACKET_BYTES);
        st = WdfIoTargetSendIoctlSynchronously(ctx->target, NULL,
            ctx->rear==CAMERA_DEPTH ? IOCTL_ELISHCAM_DEPTH_BIN_PREVIEW :
            ctx->rear ? IOCTL_ELISHCAM_REAR_PREVIEW : IOCTL_ELISHCAM_PREVIEW_IFE1,
            ctx->rear==1 ? &input : NULL, &desc, NULL, &bytes);
        if (NT_SUCCESS(st) && (bytes != PACKET_BYTES || h->version != ELISHCAM_IF_VERSION ||
            h->width != (ctx->rear==CAMERA_DEPTH ? ELISHCAM_DEPTH_BIN_WIDTH : ctx->rear ? ELISHCAM_REAR_WIDTH : ELISHCAM_WIDTH) ||
            h->height != (ctx->rear==CAMERA_DEPTH ? ELISHCAM_DEPTH_BIN_HEIGHT : ctx->rear ? ELISHCAM_REAR_HEIGHT : ELISHCAM_HEIGHT) ||
            h->bpl != (ctx->rear==CAMERA_DEPTH ? ELISHCAM_DEPTH_BIN_STRIDE : ctx->rear ? ELISHCAM_REAR_STRIDE : ELISHCAM_STRIDE) ||
            h->bytes != PACKET_BYTES - sizeof(*h) || !h->qpc_time))
            st = STATUS_DATA_ERROR;
        if (NT_SUCCESS(st)) {
            if (ctx->rear==1) {
                InterlockedExchange(&ctx->actual,(LONG)h->reserved[0]);
                InterlockedExchange(&ctx->phase,(LONG)h->reserved[3]+1);
                InterlockedExchange(&ctx->score,(LONG)h->reserved[1]);
                InterlockedExchange(&ctx->cycles,(LONG)h->reserved[2]);
            }
            Unpack((const UCHAR *)(h+1), ctx->raw, ctx->rear, h->bpl);
            consumer(arg, ctx->raw, ISP_WIDTH(ctx->rear), ISP_HEIGHT(ctx->rear));
            InterlockedExchange(&ctx->sequence, (LONG)h->seq);
            InterlockedIncrement(&ctx->accepted);
        }
    }
    if (!NT_SUCCESS(st)) { InterlockedIncrement(&ctx->failures); CloseBridge(ctx); }
    WdfWaitLockRelease(ctx->lock);
    return st;
}

VOID ElishCameraBackendWriteDiagnostics(WDFDEVICE device, ELISH_DIAGNOSTIC_WRITER writer, PVOID arg)
{
    CAMERA_BRIDGE *ctx = CameraBridge(device);
    writer(arg, L"ElishAv_BackendAcquireCount", ctx->opens);
    writer(arg, L"ElishAv_BackendAcquireStatus", ctx->openStatus);
    if (ctx->rear==1) {
        LONG policy=InterlockedCompareExchange(&ctx->focus,0,0);
        writer(arg,L"ElishAv_FocusRequested",policy<0 ? ELISH_FOCUS_AUTO : (ULONG)AV_FOCUS_VALUE(policy));
        writer(arg,L"ElishAv_FocusDac",ctx->actual);
        writer(arg,L"ElishAv_FocusContrast",ctx->score);
        writer(arg,L"ElishAv_FocusCycles",ctx->cycles);
    }
    writer(arg, L"ElishAv_SensorSequence", ctx->sequence);
    writer(arg, L"ElishAv_SensorAccepted", ctx->accepted);
    writer(arg, L"ElishAv_SensorFailures", ctx->failures);
}
VOID ElishCameraBackendRelease(WDFDEVICE device)
{
    CAMERA_BRIDGE *ctx = CameraBridge(device);
    WdfWaitLockAcquire(ctx->lock, NULL);
    CloseBridge(ctx);
    WdfWaitLockRelease(ctx->lock);
}
VOID ElishCameraBackendCleanup(WDFDEVICE device) { ElishCameraBackendRelease(device); }
