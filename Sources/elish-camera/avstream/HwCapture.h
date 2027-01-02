#pragma once

#include <ntddk.h>
#include <wdf.h>

#define ELISH_FRONT_WIDTH        1632UL
#define ELISH_FRONT_HEIGHT       1224UL
/* Rear native GRBG -> BGGR: rotate and crop a few edge pixels for 4:3. */
#define ELISH_REAR_ISP_WIDTH     2076UL
#define ELISH_REAR_ISP_HEIGHT    1558UL
#define CAMERA_DEPTH 2u
#define ELISH_DEPTH_ISP_WIDTH 1292UL
#define ELISH_DEPTH_ISP_HEIGHT 970UL
#define ISP_WIDTH(rear) ((rear)==CAMERA_DEPTH ? ELISH_DEPTH_ISP_WIDTH : (rear) ? ELISH_REAR_ISP_WIDTH : ELISH_FRONT_WIDTH)
#define ISP_HEIGHT(rear) ((rear)==CAMERA_DEPTH ? ELISH_DEPTH_ISP_HEIGHT : (rear) ? ELISH_REAR_ISP_HEIGHT : ELISH_FRONT_HEIGHT)
#define ISP_BYTES(rear) (ISP_WIDTH(rear) * ISP_HEIGHT(rear) * sizeof(USHORT))

typedef VOID
(*ELISH_RAW_CONSUMER)(
    _In_opt_ PVOID ConsumerContext,
    _In_reads_(Width * Height) const USHORT *Raw,
    _In_ ULONG Width,
    _In_ ULONG Height);

typedef VOID
(*ELISH_DIAGNOSTIC_WRITER)(
    _In_opt_ PVOID WriterContext,
    _In_ PCWSTR Name,
    _In_ ULONG Value);

/* One interlocked word binds the KS policy to its target DAC. */
#define AV_FOCUS_CONTINUOUS (-1L)
#define AV_FOCUS_AUTO (-2L)
#define AV_FOCUS_LOCKED 0x10000L
#define AV_FOCUS_VALUE(x) ((x)&0xffffL)
LONG ElishCameraFocusPhase(WDFDEVICE device);
LONG ElishCameraFocus(WDFDEVICE device, BOOLEAN set, LONG command, LONG *actual);
NTSTATUS
ElishCameraBackendInitialize(_In_ WDFDEVICE Device, _In_ UCHAR Rear);

VOID
ElishCameraBackendRelease(_In_ WDFDEVICE Device);

NTSTATUS
ElishCameraBackendCapture(
    _In_ WDFDEVICE Device,
    _In_ ELISH_RAW_CONSUMER Consumer,
    _In_opt_ PVOID ConsumerContext);

VOID
ElishCameraBackendWriteDiagnostics(
    _In_ WDFDEVICE Device,
    _In_ ELISH_DIAGNOSTIC_WRITER Writer,
    _In_opt_ PVOID WriterContext);

VOID
ElishCameraBackendCleanup(_In_ WDFDEVICE Device);
