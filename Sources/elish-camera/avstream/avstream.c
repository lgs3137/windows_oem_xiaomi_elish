// AVStream and fixed-point CPU ISP adapted from xiaomi-pad5-windows11-camera
// cpuisp/kernel/ElishCamAvStreamFrontVirtual. Hardware is owned by elish-camera.
#define AVSTREAM_BUILD 1

#include <ntddk.h>
#include <wdf.h>
#include <wdfminiport.h>
#include <devpkey.h>
#include <acpitabl.h>
#include <windef.h>
#define NOBITMAP
#include <mmreg.h>
#undef NOBITMAP
#include <unknown.h>
// The ARM64 kernel C headers leave CDECL as a compiler calling-convention
// token, while ks.h also uses it on GUID data declarations.  AVStream's
// official samples are C++; make those declarations valid in this C unit.
#ifdef CDECL
#undef CDECL
#endif
#define CDECL
#include <ks.h>
#include <ksmedia.h>
#include "HwCapture.h"

#include "AndroidFactoryTuningFront.h"
#include "AndroidFactoryTuningRear.h"
#include "ElishRearCalibration.h"
#include "../elish_camera_ioctl.h"
/* Factory color tables are module-specific. Measured LSC grids are indexed
 * in ISP space and fitted for each mounted sensor independently. */
#define FACTORY(field) (Device->Rear ? AvFactoryRear##field : AvFactoryFront##field)
#define MESH(channel) (Device->Rear==CAMERA_DEPTH ? ElishDepthLsc##channel :     Device->Rear ? ElishRearLsc##channel : AvFactoryFrontLsc##channel)

#pragma warning(disable:4100)
#pragma warning(disable:4201)

#define AV_POOL_TAG           'RVAN'
#define AV_OUTPUT_WIDTH       1280UL
#define AV_OUTPUT_HEIGHT      960UL
#define AV_COLOR_WIDTH        640UL
#define AV_COLOR_HEIGHT       480UL
#define AV_RGB_STRIDE         (AV_OUTPUT_WIDTH * 4UL)
#define AV_RGB_FRAME_BYTES    (AV_RGB_STRIDE * AV_OUTPUT_HEIGHT)
#define AV_RGB24_STRIDE       (((AV_OUTPUT_WIDTH * 3UL) + 3UL) & ~3UL)
#define AV_RGB24_FRAME_BYTES  (AV_RGB24_STRIDE * AV_OUTPUT_HEIGHT)
#define AV_NV12_BYTES         (AV_OUTPUT_WIDTH * AV_OUTPUT_HEIGHT * 3UL / 2UL)
#define AV_NV12_FOURCC        0x3231564EUL
#define AV_STATIC_NV12        AV_NV12_FOURCC, 0, 0x0010, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71
C_ASSERT((AV_OUTPUT_WIDTH | AV_OUTPUT_HEIGHT) % 2 == 0);
#define AV_TARGET_FPS         15UL
#define AV_TIMER_PERIOD_MS    8UL
#define AV_FRAME_INTERVAL     (10000000ULL / AV_TARGET_FPS)
#define AV_REFRESH_TICKS      1L
#define AV_REFRESH_FAIL_LIMIT 3L
#define AV_REFRESH_RECOVERY_TICKS 30L
#define AV_GAIN_ONE           1024UL
#define AV_RAW_LUT_SIZE       1024UL
#define AV_FRONT_ANDROID_LTM_DARK_END 151UL
#define AV_FRONT_ANDROID_LTM_BRIGHT_START 225UL
/* Android AEC/ADRC convergence speed is 0.15 per frame (154 in Q10). */
#define AV_FRONT_ANDROID_LTM_STEP_Q10 154UL
#define AV_FRONT_DENOISE_FULL_P95 48UL
#define AV_FRONT_DENOISE_OFF_P95 144UL
#define AV_DENOISE_EDGE_THRESHOLD 18UL
#define AV_DENOISE_SPATIAL_EDGE_RAW8 20UL
#define AV_BACKEND_IDLE_HOLD_MS 100UL
#define AV_CONVERSION_THREAD_PRIORITY 12
/*
 * The native Bayer detail reconstruction is the optional part of the conversion, and this
 * is the budget that decides whether a frame still gets it.  It used to be 45 ms, but a
 * conversion here measures ~58 ms without the pass, so the gate was below normal operation
 * and every single frame silently skipped it.  90 ms keeps it on: measured on the same
 * scene, detail in versus out is +9% edge energy for +3% noise (top 5% gradient 65.9 ->
 * 71.8 on a 1280x960 frame) at a cost of ~21 ms per frame, which is worth it on this
 * camera.  It still sheds one recovery frame after a real spike.
 */
#define AV_CONVERSION_OVERLOAD_US 90000L
/*
 * Luma refinement runs on the 640x480 colour grid, before the 2x output pass.
 * A 5-tap local mean doubles as the noise smoother and as the unsharp blur, so
 * a flat area is pulled towards its own mean and the high-pass there is zero:
 * sharpening can only act where the denoiser already left a real edge.
 * AV_LUMA_EDGE_LUMA8 sets where edge protection starts; the ramp runs to 2x it.
 */
#define AV_LUMA_EDGE_LUMA8       32UL
#define AV_LUMA_MOTION_EDGE_LUMA8 16UL
#define AV_LUMA_DETAIL_CLAMP     24L
#define AV_STATIC_RGB32       \
    0xe436eb7e, 0x524f, 0x11ce, 0x9f, 0x53, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70
#define AV_STATIC_RGB24       \
    0xe436eb7d, 0x524f, 0x11ce, 0x9f, 0x53, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70

typedef struct _AV_DEVICE_CONTEXT {
    PKSDEVICE KsDevice;
    PKSFILTERFACTORY FilterFactory;
    volatile LONG ExtGets, ExtSets, ExtFlags, ExtStateGets;
    volatile LONG FlashMode, PhotoState, PhotoTriggers, PhotoCompleted, PhotoFlashStatus;
    volatile LONG RunningPins, StillRunning;
    LONG CapturePhoto, RawPhoto, PendingPhoto;
    PULONG PhotoRgb;
    PUCHAR PhotoNv12;
    UCHAR Rear; /* 0 front, 1 OV13B10, CAMERA_DEPTH Hi556 */
    WDFDEVICE WdfDevice;
    HANDLE DiagnosticKey;
    PULONG volatile RgbBuffer;
    PUCHAR volatile Nv12Storage; /* Two slots, owned until conversion thread shutdown. */
    PUCHAR PublishedNv12;
    volatile LONG Nv12Active;
    volatile LONG Nv12Published;
    PULONG CaptureBuffer;
    PULONG NoiseBuffer;
    PULONG RefineBuffer;
    PUSHORT LumaHistory;
    USHORT LumaRows[3][AV_COLOR_WIDTH];
    PUSHORT RawBuffer;
    PUSHORT PendingRawBuffer;
    FAST_MUTEX RawQueueLock;
    volatile LONG ConversionCompleted;
    volatile LONG LastCaptureStatus;
    volatile LONG RawMinimum;
    volatile LONG RawMaximum;
    volatile LONG RawMean;
    volatile LONG RawNonZero;
    volatile LONG RawSampleCount;
    volatile LONG RawFirst0;
    volatile LONG RawFirst1;
    volatile LONG RgbNonBlack;
    volatile LONG RgbMinimum;
    volatile LONG RgbMaximum;
    volatile LONG RgbMean;
    volatile LONG RgbFirst;
    volatile LONG RgbCenter;
    volatile LONG DynamicBlack;
    volatile LONG DynamicWhite;
    volatile LONG PercentileBlack;
    volatile LONG PercentileWhite;
    volatile LONG StableBlack;
    volatile LONG StableWhite;
    volatile LONG StableGainR;
    volatile LONG StableGainB;
    volatile LONG StableLiftQ10;
    volatile LONG ToneInitialized;
    volatile LONG ToneLiftPasses;
    volatile LONG FactoryTuningInitialized;
    volatile LONG StableAwbRefQ10;
    volatile LONG StableCcmPosQ10;
    volatile LONG AwbRgQ14;
    volatile LONG AwbBgQ14;
    volatile LONG StableFactoryGainR;
    volatile LONG StableFactoryGainB;
    volatile LONG AndroidLtmInitialized;
    volatile LONG AndroidLtmStrengthQ10;
    volatile LONG AndroidLtmP95;
    volatile LONG DenoiseStrengthQ10;
    volatile LONG DenoiseTemporalAccepted;
    UCHAR ToneLutR[AV_RAW_LUT_SIZE];
    UCHAR ToneLutG[AV_RAW_LUT_SIZE];
    UCHAR ToneLutB[AV_RAW_LUT_SIZE];
    USHORT LinearLut[AV_RAW_LUT_SIZE];
    ULONG DetailReciprocalQ16[AV_RAW_LUT_SIZE];
    USHORT SourceXMap[AV_OUTPUT_WIDTH];
    USHORT SourceYMap[AV_OUTPUT_HEIGHT];
    USHORT FactoryLscR[AV_FACTORY_LSC_ROWS][AV_OUTPUT_WIDTH];
    USHORT FactoryLscG[AV_FACTORY_LSC_ROWS][AV_OUTPUT_WIDTH];
    USHORT FactoryLscB[AV_FACTORY_LSC_ROWS][AV_OUTPUT_WIDTH];
    USHORT FactoryLscYRow[AV_OUTPUT_HEIGHT];
    USHORT FactoryLscYWeightQ10[AV_OUTPUT_HEIGHT];
    USHORT FactoryBaseLscR[AV_COLOR_WIDTH * AV_COLOR_HEIGHT];
    USHORT FactoryBaseLscG[AV_COLOR_WIDTH * AV_COLOR_HEIGHT];
    USHORT FactoryBaseLscB[AV_COLOR_WIDTH * AV_COLOR_HEIGHT];
    volatile LONG PublishedReal;
    volatile LONG CaptureAttempted;
    volatile LONG ActivePinCount;
    volatile LONG PinStateChangeCount;
    volatile LONG LastKsStateFrom;
    volatile LONG LastKsStateTo;
    volatile LONG RetiredSessionFrames, PublishTimeouts;
    KEVENT RgbReadDone;
    volatile LONG SetPowerCount;
    volatile LONG LastPowerFrom;
    volatile LONG LastPowerTo;
    volatile LONG DevicePowerState;
    volatile LONG LastCaptureState;
    volatile LONG SetDataFormatCount;
    volatile LONG LastSetDataFormatStatus;
    volatile LONG LastFormatWidth;
    volatile LONG LastFormatHeight;
    volatile LONG LastFormatIntervalLow;
    volatile LONG LastFormatIntervalHigh;
    volatile LONG PinCreateCount;
    volatile LONG PinCloseCount;
    volatile LONG RunCount;
    volatile LONG NonRunCount;
    volatile LONG TimerTickCount;
    volatile LONG HardwareCaptureInProgress;
    volatile LONG RefreshQueueCount;
    volatile LONG RefreshStartCount;
    volatile LONG RefreshSuccessCount;
    volatile LONG RefreshFailureCount;
    volatile LONG RefreshSkipCount;
    volatile LONG LastRefreshStatus;
    volatile LONG LastCaptureDurationUs;
    volatile LONG MaximumCaptureDurationUs;
    volatile LONG LastConversionDurationUs;
    volatile LONG MaximumConversionDurationUs;
    volatile LONG AnalysisDurationUs;
    volatile LONG ColorDurationUs;
    volatile LONG RefineDurationUs;
    volatile LONG UpscaleDurationUs;
    volatile LONG ProcessCallCount;
    volatile LONG FrameDeliveredCount;
    volatile LONG LastFrameExtent;
    volatile LONG LastFrameDataUsed;
    volatile LONG LastFrameOptions;
    volatile LONG LastOffsetRemaining;
    volatile LONG LastHeaderDataMatchesOffset;
    volatile LONG LastPresentationLow;
    volatile LONG LastPresentationHigh;
    volatile LONG NoStreamPointerCount;
    volatile LONG BufferTooSmallCount;
    volatile LONG PinCreateProcessId;
    volatile LONG PinCreateThreadId;
    volatile LONG AcquireProcessId;
    volatile LONG AcquireThreadId;
    volatile LONG RunProcessId;
    volatile LONG RunThreadId;
    volatile LONG CaptureProcessId;
    volatile LONG CaptureThreadId;
    volatile LONG CaptureIrql;
    volatile LONG InterfaceEnumerateStatus;
    volatile LONG InterfacePhysicalLocationStatus;
    volatile LONG InterfacePanelIdStatus;
    volatile LONG InterfacePropertyCount;
    WDFWORKITEM CaptureWorkItem;
    WDFWORKITEM ConversionWorkItem;
    HANDLE ConversionThreadHandle;
    KEVENT ConversionWorkEvent;
    KEVENT ConversionExitEvent;
    volatile LONG ConversionThreadStopRequested;
    volatile LONG ConversionThreadRunning;
    volatile LONG ConversionThreadPriority;
    volatile LONG ConversionThreadSignalCount;
    volatile LONG ConversionThreadWakeCount;
    volatile LONG RawConversionBusy;
    volatile LONG RawCopyAccepted;
    volatile LONG RawDroppedCount;
    volatile LONG RawDuplicateCount;
    volatile LONG RawPendingValid;
    volatile LONG RawPendingWidth;
    volatile LONG RawPendingHeight;
    volatile LONG RawPendingSignature;
    volatile LONG RawPendingQueuedCount;
    volatile LONG RawPendingDequeuedCount;
    volatile LONG RawPendingOverwriteCount;
    volatile LONG RawSignature;
    volatile LONG RawWidth;
    volatile LONG RawHeight;
    volatile LONG PublishedGeneration;
    // One output pin. Never recycle its buffer during the RGB copy.
    volatile LONG Publishing;
    volatile LONG Session, CaptureSession, RawSession, PendingSession, PublishedSession;
    volatile LONG CaptureState;
    volatile LONG RefreshQueued;
    volatile LONG RefreshFailureStreak;
    WDFTIMER BackendIdleTimer;
    volatile LONG BackendIdleScheduleCount;
    volatile LONG BackendIdleCancelCount;
    volatile LONG BackendIdleFireCount;
    volatile LONG BackendIdleReleaseCount;
    volatile LONG BackendIdleSkipCount;
    volatile LONG Removing;
    volatile LONG Cleaned;
} AV_DEVICE_CONTEXT, *PAV_DEVICE_CONTEXT;

typedef struct _AV_PIN_CONTEXT {
    PKSPIN Pin;
    PAV_DEVICE_CONTEXT Device;
    WDFTIMER Timer;
    volatile LONG Running;
    volatile LONG FrameReady;
    volatile LONG RefreshTick;
    volatile LONG LastDeliveredGeneration;
    BOOLEAN Still;
    BOOLEAN OutputRgb24;
    BOOLEAN OutputNv12;
    ULONGLONG FrameNumber;
} AV_PIN_CONTEXT, *PAV_PIN_CONTEXT;

typedef struct _AV_TIMER_CONTEXT {
    PAV_PIN_CONTEXT PinContext;
} AV_TIMER_CONTEXT, *PAV_TIMER_CONTEXT;

typedef struct _AV_WORK_CONTEXT {
    PVOID DeviceContext;
} AV_WORK_CONTEXT, *PAV_WORK_CONTEXT;

typedef struct _AV_IDLE_TIMER_CONTEXT {
    PVOID DeviceContext;
} AV_IDLE_TIMER_CONTEXT, *PAV_IDLE_TIMER_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AV_TIMER_CONTEXT, AvGetTimerContext);
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AV_WORK_CONTEXT, AvGetWorkContext);
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(
    AV_IDLE_TIMER_CONTEXT, AvGetIdleTimerContext);

static WDFDRIVER g_AvWdfDriver;
static PDRIVER_UNLOAD g_AvKsUnload;

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_TIMER AvTimerCallback;
EVT_WDF_TIMER AvBackendIdleTimerCallback;
EVT_WDF_WORKITEM AvCaptureWorkItem;
EVT_WDF_WORKITEM AvConversionWorkItem;

static NTSTATUS AvDeviceAdd(PKSDEVICE Device);
static NTSTATUS AvDeviceStart(PKSDEVICE Device, PIRP Irp,
                              PCM_RESOURCE_LIST Translated,
                              PCM_RESOURCE_LIST Untranslated);
static VOID AvDeviceRemove(PKSDEVICE Device, PIRP Irp);
static VOID AvDeviceSurpriseRemoval(PKSDEVICE Device, PIRP Irp);
static VOID AvDeviceSetPower(PKSDEVICE Device, PIRP Irp,
                             DEVICE_POWER_STATE To,
                             DEVICE_POWER_STATE From);
static NTSTATUS AvPinCreate(PKSPIN Pin, PIRP Irp);
static NTSTATUS AvPinClose(PKSPIN Pin, PIRP Irp);
static NTSTATUS AvPinProcess(PKSPIN Pin);
static NTSTATUS AvPinSetDataFormat(PKSPIN Pin, PKSDATAFORMAT OldFormat,
                                   PKSMULTIPLE_ITEM OldAttributes,
                                   const KSDATARANGE *DataRange,
                                   const KSATTRIBUTE_LIST *Attributes);
static NTSTATUS AvPinSetState(PKSPIN Pin, KSSTATE To, KSSTATE From);
static NTSTATUS AvIntersectHandler(PKSFILTER Filter, PIRP Irp,
                                   PKSP_PIN PinInstance,
                                   PKSDATARANGE CallerDataRange,
                                   PKSDATARANGE DescriptorDataRange,
                                   ULONG BufferSize, PVOID Data,
                                   PULONG DataSize);
static VOID AvFrontRawConsumer(PVOID ConsumerContext, const USHORT *Raw,
                               ULONG Width, ULONG Height);
static VOID AvFrontConvertRaw(PVOID ConsumerContext, const USHORT *Raw,
                             ULONG Width, ULONG Height);
static VOID AvProcessConversionQueue(PAV_DEVICE_CONTEXT Device);
static VOID AvConversionThread(PVOID StartContext);
static NTSTATUS AvRunCapture(PAV_DEVICE_CONTEXT Device);
static NTSTATUS AvPublishInterfaceProperties(PAV_DEVICE_CONTEXT Device);

static const DEVPROPKEY AvDevpkeyDevicePanelId = {
    {
        0x8dbc9c86, 0x97a9, 0x4bff,
        { 0x9b, 0xc6, 0xbf, 0xe9, 0x5d, 0x3e, 0x6d, 0xad }
    },
    2
};

static NTSTATUS
AvPublishInterfaceProperties(_Inout_ PAV_DEVICE_CONTEXT Device)
{
    static const WCHAR frontPanel[] = L"{00000000-0000-0000-ffff-ffffffffffff}\\0000\\5";
    static const WCHAR rearPanel[]  = L"{00000000-0000-0000-ffff-ffffffffffff}\\0000\\6";
    ACPI_PLD_V2_BUFFER pld;
    PWSTR interfaces = NULL;
    PWSTR current;
    UNICODE_STRING symbolicLink;
    NTSTATUS status;
    NTSTATUS locationStatus = STATUS_NOT_FOUND;
    NTSTATUS panelStatus = STATUS_NOT_FOUND;
    ULONG count = 0;

    if (Device == NULL || Device->KsDevice == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    status = IoGetDeviceInterfaces(
        (LPGUID)&KSCATEGORY_VIDEO_CAMERA,
        Device->KsDevice->PhysicalDeviceObject,
        DEVICE_INTERFACE_INCLUDE_NONACTIVE,
        &interfaces);
    InterlockedExchange(
        &Device->InterfaceEnumerateStatus, (LONG)status);
    if (!NT_SUCCESS(status) || interfaces == NULL) {
        return status;
    }

    RtlZeroMemory(&pld, sizeof(pld));
    pld.Revision = 2;
    pld.IgnoreColor = 1;
    pld.UserVisible = 1;
    pld.Panel = Device->Rear ? AcpiPldPanelBack : AcpiPldPanelFront;
    pld.VerticalPosition = AcpiPldVPosCenter;
    pld.HorizontalPosition = AcpiPldHPosCenter;
    pld.Shape = AcpiPldShapeUnknown;
    pld.Rotation = AcpiPldRotation0;
    pld.VerticalOffset = ACPI_PLD_OFFSET_NONE;
    pld.HorizontalOffset = ACPI_PLD_OFFSET_NONE;

    for (current = interfaces; *current != L'\0';
         current += wcslen(current) + 1) {
        RtlInitUnicodeString(&symbolicLink, current);
        locationStatus = IoSetDeviceInterfacePropertyData(
            &symbolicLink,
            &DEVPKEY_Device_PhysicalDeviceLocation,
            LOCALE_NEUTRAL,
            PLUGPLAY_PROPERTY_PERSISTENT,
            DEVPROP_TYPE_BINARY,
            sizeof(pld),
            &pld);
        panelStatus = IoSetDeviceInterfacePropertyData(
            &symbolicLink,
            &AvDevpkeyDevicePanelId,
            LOCALE_NEUTRAL,
            PLUGPLAY_PROPERTY_PERSISTENT,
            DEVPROP_TYPE_STRING,
            sizeof(frontPanel),
            (PVOID)(Device->Rear ? rearPanel : frontPanel));
        count += 1;
    }
    ExFreePool(interfaces);
    InterlockedExchange(
        &Device->InterfacePhysicalLocationStatus,
        (LONG)locationStatus);
    InterlockedExchange(
        &Device->InterfacePanelIdStatus,
        (LONG)panelStatus);
    InterlockedExchange(
        &Device->InterfacePropertyCount, (LONG)count);
    if (count == 0) {
        return STATUS_NOT_FOUND;
    }
    return !NT_SUCCESS(locationStatus) ?
        locationStatus : panelStatus;
}

static VOID
AvWriteDiagnostic(_In_opt_ HANDLE Key,
                  _In_ PCWSTR Name,
                  _In_ ULONG Value)
{
    UNICODE_STRING valueName;

    if (Key == NULL) {
        return;
    }
    RtlInitUnicodeString(&valueName, Name);
    (VOID)ZwSetValueKey(
        Key, &valueName, 0, REG_DWORD, &Value, sizeof(Value));
}

static VOID
AvWriteCaptureDiagnostics(_In_ PAV_DEVICE_CONTEXT Device,
                          _In_ ULONG CaptureState)
{
    InterlockedExchange(&Device->LastCaptureState, (LONG)CaptureState);
    if (KeGetCurrentIrql()!=PASSIVE_LEVEL) return;
    AvWriteDiagnostic(Device->DiagnosticKey, L"ElishAv_Build", 6);
    if (Device->Rear==1) {
        AvWriteDiagnostic(Device->DiagnosticKey,L"ElishAv_FocusExtGets",Device->ExtGets);
        AvWriteDiagnostic(Device->DiagnosticKey,L"ElishAv_FocusExtSets",Device->ExtSets);
        AvWriteDiagnostic(Device->DiagnosticKey,L"ElishAv_FocusExtFlags",Device->ExtFlags);
        AvWriteDiagnostic(Device->DiagnosticKey,L"ElishAv_FocusStateGets",Device->ExtStateGets);
    }
    AvWriteDiagnostic(Device->DiagnosticKey, L"ElishAv_AndroidTone", 97);
    AvWriteDiagnostic(
        Device->DiagnosticKey, L"ElishAv_CaptureState", CaptureState);
    // Keep the public registry names independent of internal field names.
#define AV_WRITE_COUNTER(name, field) \
    AvWriteDiagnostic(Device->DiagnosticKey, name, \
        (ULONG)InterlockedCompareExchange(&Device->field, 0, 0))
    AV_WRITE_COUNTER(L"ElishAv_CaptureStatus", LastCaptureStatus);
    AV_WRITE_COUNTER(L"ElishAv_ConversionCompleted", ConversionCompleted);
    AV_WRITE_COUNTER(L"ElishAv_RawMinimum", RawMinimum);
    AV_WRITE_COUNTER(L"ElishAv_RawMaximum", RawMaximum);
    AV_WRITE_COUNTER(L"ElishAv_RawMean", RawMean);
    AV_WRITE_COUNTER(L"ElishAv_RawNonZero", RawNonZero);
    AV_WRITE_COUNTER(L"ElishAv_RawSampleCount", RawSampleCount);
    AV_WRITE_COUNTER(L"ElishAv_RawFirst0", RawFirst0);
    AV_WRITE_COUNTER(L"ElishAv_RawFirst1", RawFirst1);
    AV_WRITE_COUNTER(L"ElishAv_RgbNonBlack", RgbNonBlack);
    AV_WRITE_COUNTER(L"ElishAv_RgbMinimum", RgbMinimum);
    AV_WRITE_COUNTER(L"ElishAv_RgbMaximum", RgbMaximum);
    AV_WRITE_COUNTER(L"ElishAv_RgbMean", RgbMean);
    AV_WRITE_COUNTER(L"ElishAv_RgbFirst", RgbFirst);
    AV_WRITE_COUNTER(L"ElishAv_RgbCenter", RgbCenter);
    AV_WRITE_COUNTER(L"ElishAv_DynamicBlack", DynamicBlack);
    AV_WRITE_COUNTER(L"ElishAv_DynamicWhite", DynamicWhite);
    AV_WRITE_COUNTER(L"ElishAv_PercentileBlack", PercentileBlack);
    AV_WRITE_COUNTER(L"ElishAv_PercentileWhite", PercentileWhite);
    AV_WRITE_COUNTER(L"ElishAv_StableBlack", StableBlack);
    AV_WRITE_COUNTER(L"ElishAv_StableWhite", StableWhite);
    AV_WRITE_COUNTER(L"ElishAv_StableGainR", StableGainR);
    AV_WRITE_COUNTER(L"ElishAv_StableGainB", StableGainB);
    AV_WRITE_COUNTER(L"ElishAv_StableFactoryGainR", StableFactoryGainR);
    AV_WRITE_COUNTER(L"ElishAv_StableFactoryGainB", StableFactoryGainB);
    AV_WRITE_COUNTER(L"ElishAv_StableAwbRefQ10", StableAwbRefQ10);
    AV_WRITE_COUNTER(L"ElishAv_StableCcmPosQ10", StableCcmPosQ10);
    AV_WRITE_COUNTER(L"ElishAv_AwbRgQ14", AwbRgQ14);
    AV_WRITE_COUNTER(L"ElishAv_AwbBgQ14", AwbBgQ14);
    AV_WRITE_COUNTER(L"ElishAv_ToneLiftPasses", ToneLiftPasses);
    AV_WRITE_COUNTER(L"ElishAv_ToneLiftQ10", StableLiftQ10);
    AV_WRITE_COUNTER(L"ElishAv_AndroidLtmStrengthQ10", AndroidLtmStrengthQ10);
    AV_WRITE_COUNTER(L"ElishAv_AndroidLtmP95", AndroidLtmP95);
    AV_WRITE_COUNTER(L"ElishAv_DenoiseStrengthQ10", DenoiseStrengthQ10);
    AV_WRITE_COUNTER(L"ElishAv_DenoiseTemporalAccepted", DenoiseTemporalAccepted);
    AV_WRITE_COUNTER(L"ElishAv_PublishedReal", PublishedReal);
    AV_WRITE_COUNTER(L"ElishAv_Nv12Published", Nv12Published);
    AV_WRITE_COUNTER(L"ElishAv_PublishedGeneration", PublishedGeneration);
    AV_WRITE_COUNTER(L"ElishAv_RawConversionBusy", RawConversionBusy);
    AV_WRITE_COUNTER(L"ElishAv_RawCopyAccepted", RawCopyAccepted);
    AV_WRITE_COUNTER(L"ElishAv_RawDroppedCount", RawDroppedCount);
    AV_WRITE_COUNTER(L"ElishAv_RawDuplicateCount", RawDuplicateCount);
    AV_WRITE_COUNTER(L"ElishAv_RawPendingValid", RawPendingValid);
    AV_WRITE_COUNTER(L"ElishAv_RawPendingQueuedCount", RawPendingQueuedCount);
    AV_WRITE_COUNTER(L"ElishAv_RawPendingDequeuedCount", RawPendingDequeuedCount);
    AV_WRITE_COUNTER(L"ElishAv_RawPendingOverwriteCount", RawPendingOverwriteCount);
    AV_WRITE_COUNTER(L"ElishAv_ConversionThreadRunning", ConversionThreadRunning);
    AV_WRITE_COUNTER(L"ElishAv_ConversionThreadPriority", ConversionThreadPriority);
    AV_WRITE_COUNTER(L"ElishAv_ConversionThreadSignalCount", ConversionThreadSignalCount);
    AV_WRITE_COUNTER(L"ElishAv_ConversionThreadWakeCount", ConversionThreadWakeCount);
    AV_WRITE_COUNTER(L"ElishAv_CaptureAttempted", CaptureAttempted);
    AV_WRITE_COUNTER(L"ElishAv_ActivePinCount", ActivePinCount);
    AV_WRITE_COUNTER(L"ElishAv_PinStateChangeCount", PinStateChangeCount);
    AV_WRITE_COUNTER(L"ElishAv_LastKsStateFrom", LastKsStateFrom);
    AV_WRITE_COUNTER(L"ElishAv_LastKsStateTo", LastKsStateTo);
    AvWriteDiagnostic(Device->DiagnosticKey, L"ElishAv_RetiredSessionFrames", Device->RetiredSessionFrames);
    AvWriteDiagnostic(Device->DiagnosticKey, L"ElishAv_PublishTimeouts", Device->PublishTimeouts);
    AV_WRITE_COUNTER(L"ElishAv_SetPowerCount", SetPowerCount);
    AV_WRITE_COUNTER(L"ElishAv_LastPowerFrom", LastPowerFrom);
    AV_WRITE_COUNTER(L"ElishAv_LastPowerTo", LastPowerTo);
    AV_WRITE_COUNTER(L"ElishAv_DevicePowerState", DevicePowerState);
    AV_WRITE_COUNTER(L"ElishAv_SetDataFormatCount", SetDataFormatCount);
    AV_WRITE_COUNTER(L"ElishAv_LastSetDataFormatStatus", LastSetDataFormatStatus);
    AV_WRITE_COUNTER(L"ElishAv_LastFormatWidth", LastFormatWidth);
    AV_WRITE_COUNTER(L"ElishAv_LastFormatHeight", LastFormatHeight);
    AV_WRITE_COUNTER(L"ElishAv_LastFormatIntervalLow", LastFormatIntervalLow);
    AV_WRITE_COUNTER(L"ElishAv_LastFormatIntervalHigh", LastFormatIntervalHigh);
    AV_WRITE_COUNTER(L"ElishAv_PinCreateCount", PinCreateCount);
    AV_WRITE_COUNTER(L"ElishAv_PinCloseCount", PinCloseCount);
    AV_WRITE_COUNTER(L"ElishAv_RunCount", RunCount);
    AV_WRITE_COUNTER(L"ElishAv_NonRunCount", NonRunCount);
    AV_WRITE_COUNTER(L"ElishAv_TimerTickCount", TimerTickCount);
    AV_WRITE_COUNTER(L"ElishAv_HardwareCaptureInProgress", HardwareCaptureInProgress);
    AV_WRITE_COUNTER(L"ElishAv_InterfaceEnumerateStatus", InterfaceEnumerateStatus);
    AV_WRITE_COUNTER(L"ElishAv_InterfacePhysicalLocationStatus", InterfacePhysicalLocationStatus);
    AV_WRITE_COUNTER(L"ElishAv_InterfacePanelIdStatus", InterfacePanelIdStatus);
    AV_WRITE_COUNTER(L"ElishAv_InterfacePropertyCount", InterfacePropertyCount);
    AV_WRITE_COUNTER(L"ElishAv_RefreshQueueCount", RefreshQueueCount);
    AV_WRITE_COUNTER(L"ElishAv_RefreshStartCount", RefreshStartCount);
    AV_WRITE_COUNTER(L"ElishAv_RefreshSuccessCount", RefreshSuccessCount);
    AV_WRITE_COUNTER(L"ElishAv_RefreshFailureCount", RefreshFailureCount);
    AV_WRITE_COUNTER(L"ElishAv_RefreshSkipCount", RefreshSkipCount);
    AV_WRITE_COUNTER(L"ElishAv_LastRefreshStatus", LastRefreshStatus);
    AV_WRITE_COUNTER(L"ElishAv_LastCaptureDurationUs", LastCaptureDurationUs);
    AV_WRITE_COUNTER(L"ElishAv_MaximumCaptureDurationUs", MaximumCaptureDurationUs);
    AV_WRITE_COUNTER(L"ElishAv_LastConversionDurationUs", LastConversionDurationUs);
    AV_WRITE_COUNTER(L"ElishAv_MaximumConversionDurationUs", MaximumConversionDurationUs);
    AV_WRITE_COUNTER(L"ElishAv_AnalysisDurationUs", AnalysisDurationUs);
    AV_WRITE_COUNTER(L"ElishAv_ColorDurationUs", ColorDurationUs);
    AV_WRITE_COUNTER(L"ElishAv_RefineDurationUs", RefineDurationUs);
    AV_WRITE_COUNTER(L"ElishAv_UpscaleDurationUs", UpscaleDurationUs);
    AV_WRITE_COUNTER(L"ElishAv_ProcessCallCount", ProcessCallCount);
    AV_WRITE_COUNTER(L"ElishAv_FrameDeliveredCount", FrameDeliveredCount);
    AV_WRITE_COUNTER(L"ElishAv_LastFrameExtent", LastFrameExtent);
    AV_WRITE_COUNTER(L"ElishAv_LastFrameDataUsed", LastFrameDataUsed);
    AV_WRITE_COUNTER(L"ElishAv_LastFrameOptions", LastFrameOptions);
    AV_WRITE_COUNTER(L"ElishAv_LastOffsetRemaining", LastOffsetRemaining);
    AV_WRITE_COUNTER(L"ElishAv_LastHeaderDataMatchesOffset", LastHeaderDataMatchesOffset);
    AV_WRITE_COUNTER(L"ElishAv_LastPresentationLow", LastPresentationLow);
    AV_WRITE_COUNTER(L"ElishAv_LastPresentationHigh", LastPresentationHigh);
    AV_WRITE_COUNTER(L"ElishAv_NoStreamPointerCount", NoStreamPointerCount);
    AV_WRITE_COUNTER(L"ElishAv_BufferTooSmallCount", BufferTooSmallCount);
    AV_WRITE_COUNTER(L"ElishAv_PinCreateProcessId", PinCreateProcessId);
    AV_WRITE_COUNTER(L"ElishAv_PinCreateThreadId", PinCreateThreadId);
    AV_WRITE_COUNTER(L"ElishAv_AcquireProcessId", AcquireProcessId);
    AV_WRITE_COUNTER(L"ElishAv_AcquireThreadId", AcquireThreadId);
    AV_WRITE_COUNTER(L"ElishAv_RunProcessId", RunProcessId);
    AV_WRITE_COUNTER(L"ElishAv_RunThreadId", RunThreadId);
    AV_WRITE_COUNTER(L"ElishAv_CaptureProcessId", CaptureProcessId);
    AV_WRITE_COUNTER(L"ElishAv_CaptureThreadId", CaptureThreadId);
    AV_WRITE_COUNTER(L"ElishAv_CaptureIrql", CaptureIrql);
    AV_WRITE_COUNTER(L"ElishAv_BackendIdleScheduleCount", BackendIdleScheduleCount);
    AV_WRITE_COUNTER(L"ElishAv_BackendIdleCancelCount", BackendIdleCancelCount);
    AV_WRITE_COUNTER(L"ElishAv_BackendIdleFireCount", BackendIdleFireCount);
    AV_WRITE_COUNTER(L"ElishAv_BackendIdleReleaseCount", BackendIdleReleaseCount);
    AV_WRITE_COUNTER(L"ElishAv_BackendIdleSkipCount", BackendIdleSkipCount);
    AV_WRITE_COUNTER(L"ElishAv_PhotoTriggers",PhotoTriggers);
    AV_WRITE_COUNTER(L"ElishAv_PhotoCompleted",PhotoCompleted);
    AV_WRITE_COUNTER(L"ElishAv_PhotoFlashStatus",PhotoFlashStatus);
    AV_WRITE_COUNTER(L"ElishAv_FlashMode",FlashMode);
#undef AV_WRITE_COUNTER
    if (Device->WdfDevice != NULL) {
        ElishCameraBackendWriteDiagnostics(
            Device->WdfDevice,
            AvWriteDiagnostic,
            Device->DiagnosticKey);
    }
}

#include "isp.h"
#include "nv12.h"
#include "photo.h"

static VOID
AvFrontConvertRaw(_In_opt_ PVOID ConsumerContext,
                  _In_reads_(Width * Height) const USHORT *Raw,
                  _In_ ULONG Width,
                  _In_ ULONG Height)
{
    PAV_DEVICE_CONTEXT device = (PAV_DEVICE_CONTEXT)ConsumerContext;
    ULONG rgbNonBlack = 0;
    ULONG rgbMinimum = 255;
    ULONG rgbMaximum = 0;
    ULONGLONG rgbSum = 0;
    ULONG rgbSampleCount = 0;
    ULONG dynamicBlack = 0;
    ULONG dynamicWhite = 0;
    ULONG x;
    ULONG y;
    LARGE_INTEGER frequency;
    LARGE_INTEGER started;
    LARGE_INTEGER stopped;
    ULONGLONG elapsedTicks;
    ULONGLONG elapsedUs;
    LONG previousMaximum;

    if (device != NULL && device->CaptureBuffer != NULL &&
        (Width == ISP_WIDTH(device->Rear) && Height == ISP_HEIGHT(device->Rear))) {
        started = KeQueryPerformanceCounter(&frequency);
        AvBayerBggrToRgb32Scaled(
            device,
            Raw,
            device->CaptureBuffer,
            Width,
            Height,
            AV_OUTPUT_WIDTH,
            AV_OUTPUT_HEIGHT,
            &dynamicBlack,
            &dynamicWhite);
        stopped = KeQueryPerformanceCounter(NULL);
        elapsedTicks =
            (ULONGLONG)(stopped.QuadPart - started.QuadPart);
        elapsedUs = frequency.QuadPart > 0 ?
            (elapsedTicks * 1000000ULL) /
                (ULONGLONG)frequency.QuadPart :
            0;
        if (elapsedUs > MAXLONG) {
            elapsedUs = MAXLONG;
        }
        InterlockedExchange(
            &device->LastConversionDurationUs, (LONG)elapsedUs);
        previousMaximum = InterlockedCompareExchange(
            &device->MaximumConversionDurationUs, 0, 0);
        while ((LONG)elapsedUs > previousMaximum) {
            LONG observed = InterlockedCompareExchange(
                &device->MaximumConversionDurationUs,
                (LONG)elapsedUs,
                previousMaximum);
            if (observed == previousMaximum) {
                break;
            }
            previousMaximum = observed;
        }

        for (y = 0; y < AV_OUTPUT_HEIGHT; y += 4UL) {
            for (x = 0; x < AV_OUTPUT_WIDTH; x += 4UL) {
                ULONG pixel = device->CaptureBuffer[
                    y * AV_OUTPUT_WIDTH + x];
                ULONG r = (pixel >> 16) & 0xFFUL;
                ULONG g = (pixel >> 8) & 0xFFUL;
                ULONG b = pixel & 0xFFUL;
                ULONG luminance = (r + (g * 2UL) + b) / 4UL;

                if ((pixel & 0x00FFFFFFUL) != 0) {
                    rgbNonBlack += 1;
                }
                if (luminance < rgbMinimum) rgbMinimum = luminance;
                if (luminance > rgbMaximum) rgbMaximum = luminance;
                rgbSum += luminance;
                rgbSampleCount += 1;
            }
        }
        InterlockedExchange(&device->RgbNonBlack, (LONG)rgbNonBlack);
        InterlockedExchange(&device->RgbMinimum, (LONG)rgbMinimum);
        InterlockedExchange(&device->RgbMaximum, (LONG)rgbMaximum);
        InterlockedExchange(
            &device->RgbMean,
            rgbSampleCount != 0 ?
                (LONG)(rgbSum / rgbSampleCount) : 0);
        InterlockedExchange(
            &device->RgbFirst,
            (LONG)device->CaptureBuffer[0]);
        InterlockedExchange(
            &device->RgbCenter,
            (LONG)device->CaptureBuffer[
                (AV_OUTPUT_HEIGHT / 2UL) * AV_OUTPUT_WIDTH +
                (AV_OUTPUT_WIDTH / 2UL)]);
        InterlockedExchange(
            &device->DynamicBlack, (LONG)dynamicBlack);
        InterlockedExchange(
            &device->DynamicWhite, (LONG)dynamicWhite);
        InterlockedExchange(&device->ConversionCompleted, 1);
    }
}

static ULONG
AvFrontRawSignature(
    _In_reads_(PixelCount) const USHORT *Raw,
    _In_ ULONG PixelCount)
{
    ULONG signature = 2166136261UL;
    ULONG i;

    for (i = 0; i < PixelCount; i += 257UL) {
        signature ^= Raw[i];
        signature *= 16777619UL;
    }
    signature ^= Raw[PixelCount - 1UL];
    signature *= 16777619UL;
    return signature;
}

static VOID
AvFrontRawConsumer(_In_opt_ PVOID ConsumerContext,
                   _In_reads_(Width * Height) const USHORT *Raw,
                   _In_ ULONG Width,
                   _In_ ULONG Height)
{
    PAV_DEVICE_CONTEXT device = (PAV_DEVICE_CONTEXT)ConsumerContext;
    ULONG pixelCount;
    ULONG signature;
    BOOLEAN enqueueConversion = FALSE;

    if (device == NULL || Raw == NULL || device->RawBuffer == NULL ||
        device->PendingRawBuffer == NULL ||
        (device->ConversionWorkItem == NULL &&
         device->ConversionThreadHandle == NULL) ||
        InterlockedCompareExchange(&device->Removing, 0, 0) != 0 ||
        Width != ISP_WIDTH(device->Rear) || Height != ISP_HEIGHT(device->Rear)) {
        return;
    }
    pixelCount = Width * Height;
    signature = AvFrontRawSignature(Raw, pixelCount);
    ExAcquireFastMutex(&device->RawQueueLock);
    if (!device->CapturePhoto && ((InterlockedCompareExchange(
             &device->RawSignature, 0, 0) != 0 &&
         (ULONG)InterlockedCompareExchange(
             &device->RawSignature, 0, 0) == signature) ||
        (InterlockedCompareExchange(
             &device->RawPendingValid, 0, 0) != 0 &&
         (ULONG)InterlockedCompareExchange(
             &device->RawPendingSignature, 0, 0) == signature))) {
        InterlockedIncrement(&device->RawDuplicateCount);
        ExReleaseFastMutex(&device->RawQueueLock);
        return;
    }
    if (device->PendingPhoto) { ExReleaseFastMutex(&device->RawQueueLock); return; }
    if (InterlockedCompareExchange(
            &device->RawConversionBusy, 0, 0) != 0) {
        if (InterlockedCompareExchange(
                &device->RawPendingValid, 0, 0) != 0) {
            InterlockedIncrement(&device->RawPendingOverwriteCount);
            InterlockedIncrement(&device->RawDroppedCount);
        }
        RtlCopyMemory(
            device->PendingRawBuffer,
            Raw,
            (SIZE_T)pixelCount * sizeof(USHORT));
        device->PendingSession=device->CaptureSession; device->PendingPhoto=device->CapturePhoto;
        InterlockedExchange(&device->RawPendingWidth, (LONG)Width);
        InterlockedExchange(&device->RawPendingHeight, (LONG)Height);
        InterlockedExchange(
            &device->RawPendingSignature, (LONG)signature);
        KeMemoryBarrier();
        InterlockedExchange(&device->RawPendingValid, 1);
        InterlockedIncrement(&device->RawPendingQueuedCount);
    } else {
        InterlockedExchange(&device->RawConversionBusy, 1);
        RtlCopyMemory(
            device->RawBuffer,
            Raw,
            (SIZE_T)pixelCount * sizeof(USHORT));
        device->RawSession=device->CaptureSession; device->RawPhoto=device->CapturePhoto;
        InterlockedExchange(&device->RawWidth, (LONG)Width);
        InterlockedExchange(&device->RawHeight, (LONG)Height);
        InterlockedExchange(&device->RawSignature, (LONG)signature);
        KeMemoryBarrier();
        enqueueConversion = TRUE;
    }
    InterlockedExchange(&device->RawCopyAccepted, 1);
    ExReleaseFastMutex(&device->RawQueueLock);
    if (enqueueConversion) {
        if (device->ConversionThreadHandle != NULL &&
            InterlockedCompareExchange(
                &device->ConversionThreadRunning, 0, 0) != 0) {
            InterlockedIncrement(&device->ConversionThreadSignalCount);
            KeSetEvent(
                &device->ConversionWorkEvent, IO_NO_INCREMENT, FALSE);
        } else {
            WdfWorkItemEnqueue(device->ConversionWorkItem);
        }
    }
}

// The reader can run at DISPATCH_LEVEL and never waits. The conversion
// worker may wait briefly for an in-progress copy. A signal from a previous
// copy is harmless because the interlocked ownership check is repeated.
static BOOLEAN AvBeginPublish(PAV_DEVICE_CONTEXT d)
{
    LARGE_INTEGER timeout;
    timeout.QuadPart=-100000; // 10 ms per wait, at most two waits
    for (ULONG n=0;n<3;++n) {
        if (d->RawSession!=InterlockedCompareExchange(&d->Session,0,0)) {
            InterlockedIncrement(&d->RetiredSessionFrames);
            return FALSE;
        }
        if (InterlockedCompareExchange(&d->Publishing,1,0)==0) return TRUE;
        if (n==2 || KeGetCurrentIrql()!=PASSIVE_LEVEL ||
            KeWaitForSingleObject(&d->RgbReadDone,Executive,KernelMode,FALSE,&timeout)!=STATUS_SUCCESS) break;
    }
    InterlockedIncrement(&d->PublishTimeouts);
    InterlockedIncrement(&d->RawDroppedCount);
    return FALSE;
}

static VOID
AvProcessConversionQueue(_Inout_ PAV_DEVICE_CONTEXT device)
{
    PULONG oldBuffer;
    ULONG width;
    ULONG height;
    BOOLEAN processPending;

    if (device == NULL || device->RawBuffer == NULL ||
        InterlockedCompareExchange(&device->Removing, 0, 0) != 0) {
        if (device != NULL) {
            InterlockedExchange(&device->RawConversionBusy, 0);
        }
        return;
    }

    do {
        width = (ULONG)InterlockedCompareExchange(
            &device->RawWidth, 0, 0);
        height = (ULONG)InterlockedCompareExchange(
            &device->RawHeight, 0, 0);
        InterlockedExchange(&device->ConversionCompleted, 0);
        InterlockedExchange(&device->RawMinimum, 0);
        InterlockedExchange(&device->RawMaximum, 0);
        InterlockedExchange(&device->RawMean, 0);
        InterlockedExchange(&device->RawNonZero, 0);
        InterlockedExchange(&device->RawSampleCount, 0);
        InterlockedExchange(&device->RawFirst0, 0);
        InterlockedExchange(&device->RawFirst1, 0);
        InterlockedExchange(&device->RgbNonBlack, 0);
        InterlockedExchange(&device->RgbMinimum, 0);
        InterlockedExchange(&device->RgbMaximum, 0);
        InterlockedExchange(&device->RgbMean, 0);
        InterlockedExchange(&device->RgbFirst, 0);
        InterlockedExchange(&device->RgbCenter, 0);
        InterlockedExchange(&device->DynamicBlack, 0);
        InterlockedExchange(&device->DynamicWhite, 0);

        AvFrontConvertRaw(device, device->RawBuffer, width, height);
        if (device->ConversionCompleted) AvPhotoPublish(device);
        if (InterlockedCompareExchange(
                &device->ConversionCompleted, 0, 0) != 0 &&
            InterlockedCompareExchange(&device->RawNonZero, 0, 0) > 100 &&
            InterlockedCompareExchange(&device->RawMaximum, 0, 0) >
                InterlockedCompareExchange(&device->RawMinimum, 0, 0) &&
            InterlockedCompareExchange(&device->RgbNonBlack, 0, 0) > 100) {
            /* Only this worker writes slots. Prepare the inactive slot before
             * taking the publish lock. Readers only copy a completed frame. */
            PUCHAR packed = NULL;
            if (InterlockedCompareExchange(&device->Nv12Active, 0, 0)) {
                packed = device->Nv12Storage;
                if (packed == device->PublishedNv12) packed += AV_NV12_BYTES;
                AvPackNv12(device->CaptureBuffer, packed, AV_OUTPUT_WIDTH, AV_OUTPUT_HEIGHT);
            }
            if (AvBeginPublish(device)) {
                device->PublishedNv12 = packed;
                if (packed) InterlockedIncrement(&device->Nv12Published);
                oldBuffer = (PULONG)InterlockedExchangePointer(
                    (PVOID volatile *)&device->RgbBuffer,
                    device->CaptureBuffer);
                device->CaptureBuffer = oldBuffer;
                device->PublishedSession=device->RawSession;
                InterlockedIncrement(&device->PublishedGeneration);
                InterlockedExchange(&device->PublishedReal, 1);
                InterlockedExchange(&device->CaptureState, 2);
                InterlockedExchange(&device->Publishing,0);
            }
        }
        KeMemoryBarrier();

        processPending = FALSE;
        ExAcquireFastMutex(&device->RawQueueLock);
        if (InterlockedCompareExchange(&device->Removing, 0, 0) == 0 &&
            InterlockedCompareExchange(
                &device->RawPendingValid, 0, 0) != 0) {
            PUSHORT oldRaw = device->RawBuffer;

            device->RawBuffer = device->PendingRawBuffer;
            device->PendingRawBuffer = oldRaw;
            device->RawSession=device->PendingSession; device->RawPhoto=device->PendingPhoto; device->PendingPhoto=0;
            InterlockedExchange(
                &device->RawWidth,
                InterlockedCompareExchange(
                    &device->RawPendingWidth, 0, 0));
            InterlockedExchange(
                &device->RawHeight,
                InterlockedCompareExchange(
                    &device->RawPendingHeight, 0, 0));
            InterlockedExchange(
                &device->RawSignature,
                InterlockedCompareExchange(
                    &device->RawPendingSignature, 0, 0));
            InterlockedExchange(&device->RawPendingValid, 0);
            InterlockedIncrement(&device->RawPendingDequeuedCount);
            processPending = TRUE;
        } else {
            InterlockedExchange(&device->RawConversionBusy, 0);
        }
        ExReleaseFastMutex(&device->RawQueueLock);
    } while (processPending);
}

VOID
AvConversionWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PAV_WORK_CONTEXT workContext = AvGetWorkContext(WorkItem);

    if (workContext == NULL || workContext->DeviceContext == NULL) {
        return;
    }
    AvProcessConversionQueue(
        (PAV_DEVICE_CONTEXT)workContext->DeviceContext);
}

static VOID
AvConversionThread(_In_ PVOID StartContext)
{
    PAV_DEVICE_CONTEXT device =
        (PAV_DEVICE_CONTEXT)StartContext;

    (VOID)KeSetPriorityThread(
        KeGetCurrentThread(), AV_CONVERSION_THREAD_PRIORITY);
    InterlockedExchange(
        &device->ConversionThreadPriority,
        AV_CONVERSION_THREAD_PRIORITY);
    while (InterlockedCompareExchange(
               &device->ConversionThreadStopRequested, 0, 0) == 0) {
        NTSTATUS waitStatus = KeWaitForSingleObject(
            &device->ConversionWorkEvent,
            Executive,
            KernelMode,
            FALSE,
            NULL);

        if (!NT_SUCCESS(waitStatus) ||
            InterlockedCompareExchange(
                &device->ConversionThreadStopRequested, 0, 0) != 0) {
            break;
        }
        InterlockedIncrement(&device->ConversionThreadWakeCount);
        AvProcessConversionQueue(device);
    }
    InterlockedExchange(&device->ConversionThreadRunning, 0);
    KeSetEvent(&device->ConversionExitEvent, IO_NO_INCREMENT, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static BOOLEAN g_LegacyFrontOnly=TRUE;
static const GUID AvFilterReferenceGuid =
    { 0xce459ce2, 0x8573, 0x4618,
      { 0xb3, 0x25, 0x94, 0x6f, 0x73, 0x2a, 0x3b, 0x9e } };
static const GUID AvPinCategoryCapture =
    { 0xfb6c4281, 0x0353, 0x11d1,
      { 0x90, 0x5f, 0x00, 0x00, 0xc0, 0xcc, 0x16, 0xba } };
static const GUID AvPinCategoryStill={STATIC_PINNAME_IMAGE};
static const GUID AvPinNameCapture = { STATIC_PINNAME_VIDEO_CAPTURE };
static const GUID AvSubtypeNv12 = { AV_STATIC_NV12 };
static const GUID AvSubtypeRgb32 = { AV_STATIC_RGB32 };
static const GUID AvSubtypeRgb24 = { AV_STATIC_RGB24 };
static const GUID AvFilterCategories[] = {
    { STATIC_KSCATEGORY_VIDEO_CAMERA },
    { STATIC_KSCATEGORY_VIDEO },
    { STATIC_KSCATEGORY_CAPTURE }
};

#define AV_VIDEO_RANGE(subtype, bits, compression, bytesPerFrame) \
{ \
    { sizeof(KS_DATARANGE_VIDEO), 0, bytesPerFrame, 0, \
      STATICGUIDOF(KSDATAFORMAT_TYPE_VIDEO), \
      { subtype }, \
      STATICGUIDOF(KSDATAFORMAT_SPECIFIER_VIDEOINFO) }, \
    TRUE, FALSE, 0, 0, \
    { STATICGUIDOF(KSDATAFORMAT_TYPE_VIDEO), KS_AnalogVideo_None, \
      { AV_OUTPUT_WIDTH, AV_OUTPUT_HEIGHT }, \
      { AV_OUTPUT_WIDTH, AV_OUTPUT_HEIGHT }, \
      { AV_OUTPUT_WIDTH, AV_OUTPUT_HEIGHT }, \
      1, 1, 1, 1, \
      { AV_OUTPUT_WIDTH, AV_OUTPUT_HEIGHT }, \
      { AV_OUTPUT_WIDTH, AV_OUTPUT_HEIGHT }, \
      1, 1, 0, 0, 0, 0, \
      (LONGLONG)AV_FRAME_INTERVAL, (LONGLONG)AV_FRAME_INTERVAL, \
      (LONGLONG)bytesPerFrame * AV_TARGET_FPS * 8, \
      (LONGLONG)bytesPerFrame * AV_TARGET_FPS * 8 }, \
    { { 0, 0, 0, 0 }, \
      { 0, 0, 0, 0 }, \
      (DWORD)(bytesPerFrame * AV_TARGET_FPS * 8), 0, \
      (REFERENCE_TIME)AV_FRAME_INTERVAL, \
      { sizeof(KS_BITMAPINFOHEADER), (LONG)AV_OUTPUT_WIDTH, \
        (LONG)AV_OUTPUT_HEIGHT, 1, bits, compression, \
        bytesPerFrame, 0, 0, 0, 0 } } \
}
static KS_DATARANGE_VIDEO AvVideoFormatRgb32 = AV_VIDEO_RANGE(AV_STATIC_RGB32, 32, KS_BI_RGB, AV_RGB_FRAME_BYTES);
static KS_DATARANGE_VIDEO AvVideoFormatRgb24 = AV_VIDEO_RANGE(AV_STATIC_RGB24, 24, KS_BI_RGB, AV_RGB24_FRAME_BYTES);
static KS_DATARANGE_VIDEO AvVideoFormatNv12 = AV_VIDEO_RANGE(AV_STATIC_NV12, 12, AV_NV12_FOURCC, AV_NV12_BYTES);
#undef AV_VIDEO_RANGE

static PKSDATARANGE AvPinRanges[] = {
    (PKSDATARANGE)&AvVideoFormatNv12,
    (PKSDATARANGE)&AvVideoFormatRgb32,
    (PKSDATARANGE)&AvVideoFormatRgb24
};

static NTSTATUS
AvIntersectHandler(_In_ PKSFILTER Filter,
                   _In_ PIRP Irp,
                   _In_ PKSP_PIN PinInstance,
                   _In_ PKSDATARANGE CallerDataRange,
                   _In_ PKSDATARANGE DescriptorDataRange,
                   _In_ ULONG BufferSize,
                   _Out_writes_bytes_opt_(BufferSize) PVOID Data,
                   _Out_ PULONG DataSize)
{
    PKS_DATARANGE_VIDEO caller;
    PKS_DATARANGE_VIDEO descriptor;
    PKS_DATAFORMAT_VIDEOINFOHEADER result;
    ULONG formatSize = sizeof(KSDATAFORMAT) + sizeof(KS_VIDEOINFOHEADER);
    PKSDEVICE ks=Filter ? KsFilterGetDevice(Filter) : NULL;
    PAV_DEVICE_CONTEXT d=ks ? ks->Context : NULL;
    if (d) {
        AvWriteDiagnostic(d->DiagnosticKey,L"ElishAv_IntersectCallerBytes",CallerDataRange ? CallerDataRange->FormatSize : 0);
        AvWriteDiagnostic(d->DiagnosticKey,L"ElishAv_IntersectDescriptorBytes",DescriptorDataRange ? DescriptorDataRange->FormatSize : 0);
        AvWriteDiagnostic(d->DiagnosticKey,L"ElishAv_IntersectSpecifier",CallerDataRange ? CallerDataRange->Specifier.Data1 : 0);
        AvWriteDiagnostic(d->DiagnosticKey,L"ElishAv_IntersectPin",PinInstance ? PinInstance->PinId : ~0u);
    }

    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(PinInstance);

    if (CallerDataRange == NULL || DescriptorDataRange == NULL ||
        DataSize == NULL ||
        CallerDataRange->FormatSize < sizeof(KS_DATARANGE_VIDEO) ||
        DescriptorDataRange->FormatSize < sizeof(KS_DATARANGE_VIDEO) ||
        !IsEqualGUIDAligned(&CallerDataRange->Specifier,
                            &KSDATAFORMAT_SPECIFIER_VIDEOINFO)) {
        return STATUS_NO_MATCH;
    }

    caller = (PKS_DATARANGE_VIDEO)CallerDataRange;
    descriptor = (PKS_DATARANGE_VIDEO)DescriptorDataRange;
    if (d) {
        AvWriteDiagnostic(d->DiagnosticKey,L"ElishAv_IntersectCallerFixed",caller->bFixedSizeSamples);
        AvWriteDiagnostic(d->DiagnosticKey,L"ElishAv_IntersectCallerTemporal",caller->bTemporalCompression);
        AvWriteDiagnostic(d->DiagnosticKey,L"ElishAv_IntersectBufferBytes",BufferSize);
    }
    if (caller->bFixedSizeSamples != descriptor->bFixedSizeSamples ||
        caller->bTemporalCompression != descriptor->bTemporalCompression) {
        return STATUS_NO_MATCH;
    }

    *DataSize = formatSize;
    if (BufferSize == 0) {
        return STATUS_BUFFER_OVERFLOW;
    }
    if (Data == NULL || BufferSize < formatSize) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    result = (PKS_DATAFORMAT_VIDEOINFOHEADER)Data;
    RtlZeroMemory(result, formatSize);
    RtlCopyMemory(&result->DataFormat,
                  DescriptorDataRange,
                  sizeof(KSDATAFORMAT));
    result->DataFormat.FormatSize = formatSize;
    result->DataFormat.SampleSize = DescriptorDataRange->SampleSize;
    RtlCopyMemory(&result->VideoInfoHeader,
                  &descriptor->VideoInfoHeader,
                  sizeof(KS_VIDEOINFOHEADER));
    return STATUS_SUCCESS;
}

DECLARE_SIMPLE_FRAMING_EX(
    AvPinAllocatorFraming,
    STATICGUIDOF(KSMEMORY_TYPE_KERNEL_NONPAGED),
    KSALLOCATOR_REQUIREMENTF_SYSTEM_MEMORY |
        KSALLOCATOR_REQUIREMENTF_PREFERENCES_ONLY,
    2, 0, AV_NV12_BYTES, AV_RGB_FRAME_BYTES);

static const KSPIN_DISPATCH AvPinDispatch = {
    AvPinCreate,
    AvPinClose,
    AvPinProcess,
    NULL,
    AvPinSetDataFormat,
    AvPinSetState,
    NULL,
    NULL,
    NULL,
    NULL
};

static const KSPIN_DESCRIPTOR_EX AvPinDescriptors[] = {
    {
        &AvPinDispatch,
        NULL,
        {
            0, NULL,
            0, NULL,
            RTL_NUMBER_OF(AvPinRanges), AvPinRanges,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_BOTH,
            &AvPinCategoryCapture,
            &AvPinNameCapture,
            0
        },
        KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY |
            KSPIN_FLAG_DO_NOT_INITIATE_PROCESSING |
            KSPIN_FLAG_FIXED_FORMAT,
        1,
        0,
        &AvPinAllocatorFraming,
        AvIntersectHandler
    },
    {
        &AvPinDispatch,
        NULL,
        {
            0, NULL,
            0, NULL,
            RTL_NUMBER_OF(AvPinRanges), AvPinRanges,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_BOTH,
            &AvPinCategoryStill,
            &AvPinCategoryStill,
            0
        },
        KSPIN_FLAG_PROCESS_IN_RUN_STATE_ONLY |
            KSPIN_FLAG_DO_NOT_INITIATE_PROCESSING |
            KSPIN_FLAG_FIXED_FORMAT,
        1,
        0,
        &AvPinAllocatorFraming,
        AvIntersectHandler
    }
};

static const KSFILTER_DISPATCH AvFilterDispatch = {
    NULL, NULL, NULL, NULL
};

/* Absolute driver steps, increasing towards near focus. Auto is continuous.
 * Only OV13B10 has a VCM. GET and SET on either fixed lens are rejected. */
static NTSTATUS AvFocusProperty(PIRP irp, PKSIDENTIFIER property, PVOID data)
{
    PKSFILTER filter=KsGetFilterFromIrp(irp);
    PKSDEVICE ks=filter ? KsFilterGetDevice(filter) : NULL;
    PAV_DEVICE_CONTEXT device=ks ? (PAV_DEVICE_CONTEXT)ks->Context : NULL;
    PKSPROPERTY_CAMERACONTROL_S control=(PKSPROPERTY_CAMERACONTROL_S)data;
    BOOLEAN set=(property->Flags & KSPROPERTY_TYPE_SET)!=0;
    LONG command=-1, actual;
    if (!device || device->Rear!=1 || !device->WdfDevice) return STATUS_NOT_SUPPORTED;
    if (!control) return STATUS_INVALID_PARAMETER;
    if (set) {
        if (control->Flags==KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL) {
            if (control->Value<0 || control->Value>(LONG)ELISH_FOCUS_MAX) return STATUS_INVALID_PARAMETER;
            command=control->Value;
        } else if (control->Flags!=KSPROPERTY_CAMERACONTROL_FLAGS_AUTO) return STATUS_INVALID_PARAMETER;
    }
    command=ElishCameraFocus(device->WdfDevice,set,command,&actual);
    if (!set) {
        control->Property=*property;
        control->Capabilities=KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL | KSPROPERTY_CAMERACONTROL_FLAGS_AUTO;
        control->Flags=command<0 ? KSPROPERTY_CAMERACONTROL_FLAGS_AUTO : KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
        control->Value=command<0 ? actual : AV_FOCUS_VALUE(command);
        irp->IoStatus.Information=sizeof(*control);
    }
    return STATUS_SUCCESS;
}
static const KSPROPERTY_STEPPING_LONG AvFocusRange={1,0,{{0,ELISH_FOCUS_MAX}}};
static const LONG AvFocusDefault=256;
static const KSPROPERTY_MEMBERSLIST AvFocusMembers[]={
    {{KSPROPERTY_MEMBER_STEPPEDRANGES,sizeof(AvFocusRange),1,0},&AvFocusRange},
    {{KSPROPERTY_MEMBER_VALUES,sizeof(LONG),1,KSPROPERTY_MEMBER_FLAG_DEFAULT},&AvFocusDefault}
};
static const KSPROPERTY_VALUES AvFocusValues={
    {{{{STATIC_KSPROPTYPESETID_General},VT_I4,0}}},RTL_NUMBER_OF(AvFocusMembers),AvFocusMembers
};
static DEFINE_KSPROPERTY_TABLE(AvCameraItems) {
    DEFINE_KSPROPERTY_ITEM(KSPROPERTY_CAMERACONTROL_FOCUS,AvFocusProperty,sizeof(KSPROPERTY),
        sizeof(KSPROPERTY_CAMERACONTROL_S),AvFocusProperty,&AvFocusValues,0,NULL,NULL,0)
};
static const GUID AvControlSet={STATIC_PROPSETID_VIDCAP_CAMERACONTROL};
/* The extended WinRT focus mode property commits the requested policy. The
 * event acknowledges configuration. Lens motion occurs at frame boundaries,
 * so configuring a closed stream does not power up the camera. */
typedef struct {
    KSCAMERA_EXTENDEDPROP_HEADER Header;
    KSCAMERA_EXTENDEDPROP_VIDEOPROCSETTING Focus;
} AV_EXT_FOCUS;
static const GUID AvExtendedControl={STATIC_KSPROPERTYSETID_ExtendedCameraControl};
static const GUID AvExtendedEvent={STATIC_KSEVENTSETID_ExtendedCameraControl};
static NTSTATUS AvExtendedFocus(PIRP irp, PKSIDENTIFIER property, PVOID data)
{
    PKSFILTER filter=KsGetFilterFromIrp(irp);
    PKSDEVICE ks=filter ? KsFilterGetDevice(filter) : NULL;
    PAV_DEVICE_CONTEXT device=ks ? (PAV_DEVICE_CONTEXT)ks->Context : NULL;
    AV_EXT_FOCUS *p=(AV_EXT_FOCUS*)data;
    BOOLEAN set=(property->Flags & KSPROPERTY_TYPE_SET)!=0;
    ULONG size=IoGetCurrentIrpStackLocation(irp)->Parameters.DeviceIoControl.OutputBufferLength;
    const ULONGLONG locked=KSCAMERA_EXTENDEDPROP_VIDEOPROCFLAG_LOCK;
    const ULONGLONG manual=KSCAMERA_EXTENDEDPROP_VIDEOPROCFLAG_MANUAL;
    const ULONGLONG continuous=KSCAMERA_EXTENDEDPROP_FOCUS_CONTINUOUS;
    const ULONGLONG automatic=KSCAMERA_EXTENDEDPROP_VIDEOPROCFLAG_AUTO;
    const ULONGLONG full=KSCAMERA_EXTENDEDPROP_FOCUS_RANGE_FULLRANGE;
    LONG command=-1,actual;
    if (!device || device->Rear!=1 || !device->WdfDevice) return STATUS_NOT_SUPPORTED;
    if (property->Id==KSPROPERTY_CAMERACONTROL_EXTENDED_FOCUSSTATE) {
        ULONG bytes=sizeof(KSCAMERA_EXTENDEDPROP_HEADER)+sizeof(KSCAMERA_EXTENDEDPROP_VALUE);
        if (set) return STATUS_NOT_SUPPORTED;
        if (!size) { irp->IoStatus.Information=bytes; return STATUS_BUFFER_OVERFLOW; }
        if (size<bytes || !p) return STATUS_BUFFER_TOO_SMALL;
        InterlockedIncrement(&device->ExtStateGets);
        RtlZeroMemory(p,bytes);
        p->Header.Version=1;
        p->Header.PinId=KSCAMERA_EXTENDEDPROP_FILTERSCOPE;
        p->Header.Size=bytes;
        switch (ElishCameraFocusPhase(device->WdfDevice)) {
        case 1: case 2: p->Header.Flags=KSCAMERA_EXTENDEDPROP_FOCUSSTATE_FOCUSED; break;
        case 3: p->Header.Flags=KSCAMERA_EXTENDEDPROP_FOCUSSTATE_SEARCHING; break;
        case 4: p->Header.Flags=KSCAMERA_EXTENDEDPROP_FOCUSSTATE_LOST; break;
        default: p->Header.Flags=KSCAMERA_EXTENDEDPROP_FOCUSSTATE_UNINITIALIZED; break;
        }
        irp->IoStatus.Information=bytes;
        return STATUS_SUCCESS;
    }
    if (!size && !set) { irp->IoStatus.Information=sizeof(*p); return STATUS_BUFFER_OVERFLOW; }
    if (size<sizeof(*p) || !p) return STATUS_BUFFER_TOO_SMALL;
    if (set) {
        ULONGLONG mode=p->Header.Flags&~full;
        InterlockedIncrement(&device->ExtSets);
        InterlockedExchange(&device->ExtFlags,(LONG)p->Header.Flags);
        if (p->Header.Version!=1 || p->Header.PinId!=KSCAMERA_EXTENDEDPROP_FILTERSCOPE ||
            p->Header.Size!=sizeof(*p)) return STATUS_INVALID_PARAMETER;
        /* Configuration completes inline. Cancellation after completion is a no-op. */
        if (p->Header.Flags & KSCAMERA_EXTENDEDPROP_FLAG_CANCELOPERATION) return STATUS_SUCCESS;
        if (mode==manual) {
            command=p->Focus.VideoProc.Value.l;
            if (command<0 || command>(LONG)ELISH_FOCUS_MAX) return STATUS_INVALID_PARAMETER;
        } else if (mode==locked || mode==(automatic|locked)) {
            /* Freeze the last measured lens position, even across pin restarts. */
            LONG prior=ElishCameraFocus(device->WdfDevice,FALSE,0,&actual);
            command=AV_FOCUS_LOCKED | (prior<0 ? actual : AV_FOCUS_VALUE(prior));
        } else if (mode==automatic) {
            command=AV_FOCUS_AUTO;
        } else if (mode!=continuous) {
            return STATUS_INVALID_PARAMETER;
        }
    }
    command=ElishCameraFocus(device->WdfDevice,set,command,&actual);
    if (set) {
        KsGenerateEvents(filter,&AvExtendedEvent,KSPROPERTY_CAMERACONTROL_EXTENDED_FOCUSMODE,0,NULL,NULL,NULL);
    } else {
        RtlZeroMemory(p,sizeof(*p));
        p->Header.Version=1;
        p->Header.PinId=KSCAMERA_EXTENDEDPROP_FILTERSCOPE;
        p->Header.Size=sizeof(*p);
        InterlockedIncrement(&device->ExtGets);
        p->Header.Capability=KSCAMERA_EXTENDEDPROP_CAPS_ASYNCCONTROL|
            KSCAMERA_EXTENDEDPROP_CAPS_CANCELLABLE|automatic|manual|locked|continuous|full;
        p->Header.Flags=command==AV_FOCUS_CONTINUOUS ? continuous|full :
            command==AV_FOCUS_AUTO ? automatic|full : (command&AV_FOCUS_LOCKED) ? automatic|locked|full : manual;
        p->Focus.Max=ELISH_FOCUS_MAX;
        p->Focus.Step=1;
        p->Focus.VideoProc.Value.l=command<0 ? actual : AV_FOCUS_VALUE(command);
        irp->IoStatus.Information=sizeof(*p);
    }
    return STATUS_SUCCESS;
}
static DEFINE_KSEVENT_TABLE(AvFocusEvents) {
    DEFINE_KSEVENT_ITEM(KSPROPERTY_CAMERACONTROL_EXTENDED_FOCUSMODE,sizeof(KSEVENTDATA),0,
        KsDefaultAddEventHandler,NULL,NULL)
};
static const KSEVENT_SET AvCameraEvents[]={
    DEFINE_KSEVENT_SET(&AvExtendedEvent,RTL_NUMBER_OF(AvFocusEvents),AvFocusEvents)
};
static DEFINE_KSPROPERTY_TABLE(AvExtendedItems) {
    DEFINE_KSPROPERTY_ITEM(KSPROPERTY_CAMERACONTROL_EXTENDED_FLASHMODE,AvFlashProperty,
        sizeof(KSPROPERTY),0,AvFlashProperty,NULL,0,NULL,NULL,0),
    DEFINE_KSPROPERTY_ITEM(KSPROPERTY_CAMERACONTROL_EXTENDED_FOCUSSTATE,AvExtendedFocus,
        sizeof(KSPROPERTY),0,NULL,NULL,0,NULL,NULL,0),
    DEFINE_KSPROPERTY_ITEM(KSPROPERTY_CAMERACONTROL_EXTENDED_FOCUSMODE,AvExtendedFocus,
        sizeof(KSPROPERTY),0,AvExtendedFocus,NULL,0,NULL,NULL,0)
};
static const KSPROPERTY_SET AvCameraSets[]={
    {&AvVideoControl,RTL_NUMBER_OF(AvPhotoItems),AvPhotoItems,0,NULL},
    {&AvExtendedControl,RTL_NUMBER_OF(AvExtendedItems),AvExtendedItems,0,NULL},
    {&AvControlSet, RTL_NUMBER_OF(AvCameraItems),AvCameraItems,0,NULL}
};
static DEFINE_KSAUTOMATION_TABLE(AvAutomation) {
    DEFINE_KSAUTOMATION_PROPERTIES(AvCameraSets), DEFINE_KSAUTOMATION_METHODS_NULL, DEFINE_KSAUTOMATION_EVENTS(AvCameraEvents)
};
static const KSFILTER_DESCRIPTOR AvFilterDescriptor = {
    &AvFilterDispatch,
    &AvAutomation,
    KSFILTER_DESCRIPTOR_VERSION,
    KSFILTER_FLAG_PRIORITIZE_REFERENCEGUID,
    &AvFilterReferenceGuid,
    RTL_NUMBER_OF(AvPinDescriptors),
    sizeof(AvPinDescriptors[0]),
    AvPinDescriptors,
    RTL_NUMBER_OF(AvFilterCategories),
    AvFilterCategories,
    0,
    sizeof(KSNODE_DESCRIPTOR),
    NULL,
    0,
    NULL,
    NULL
};

/* Modern camera enumeration retains all sensors. Legacy DirectShow clients
 * that always pick entry zero see only the front camera in compatibility mode.
 * Select categories before publishing the factory; toggling interface state
 * afterwards does not remove the DirectShow cached filter registration. */
static const KSFILTER_DESCRIPTOR AvModernFilterDescriptor = {
    &AvFilterDispatch, &AvAutomation, KSFILTER_DESCRIPTOR_VERSION,
    KSFILTER_FLAG_PRIORITIZE_REFERENCEGUID, &AvFilterReferenceGuid,
    RTL_NUMBER_OF(AvPinDescriptors), sizeof(AvPinDescriptors[0]), AvPinDescriptors,
    1, AvFilterCategories,
    0, sizeof(KSNODE_DESCRIPTOR), NULL, 0, NULL, NULL
};

static const KSDEVICE_DISPATCH AvDeviceDispatch = {
    AvDeviceAdd,
    AvDeviceStart,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    NULL,
    AvDeviceRemove,
    NULL,
    AvDeviceSurpriseRemoval,
    NULL,
    AvDeviceSetPower,
    NULL
};

static const KSDEVICE_DESCRIPTOR AvDeviceDescriptor = {
    &AvDeviceDispatch,
    0,
    NULL,
    KSDEVICE_DESCRIPTOR_VERSION
};

VOID
AvBackendIdleTimerCallback(_In_ WDFTIMER Timer)
{
    PAV_IDLE_TIMER_CONTEXT timerContext =
        AvGetIdleTimerContext(Timer);
    PAV_DEVICE_CONTEXT device =
        timerContext != NULL ?
            (PAV_DEVICE_CONTEXT)timerContext->DeviceContext :
            NULL;

    if (device == NULL) {
        return;
    }
    InterlockedIncrement(&device->BackendIdleFireCount);
    if (InterlockedCompareExchange(&device->Removing, 0, 0) != 0 ||
        InterlockedCompareExchange(&device->ActivePinCount, 0, 0) != 0 ||
        InterlockedCompareExchange(
            &device->HardwareCaptureInProgress, 0, 0) != 0 ||
        device->WdfDevice == NULL) {
        InterlockedIncrement(&device->BackendIdleSkipCount);
        return;
    }

    InterlockedIncrement(&device->BackendIdleReleaseCount);
    ElishCameraBackendRelease(device->WdfDevice);
    AvWriteCaptureDiagnostics(
        device,
        (ULONG)InterlockedCompareExchange(
            &device->LastCaptureState, 0, 0));
}

static NTSTATUS
AvDeviceAdd(_In_ PKSDEVICE Device)
{
    PAV_DEVICE_CONTEXT avContext = NULL;
    PAV_IDLE_TIMER_CONTEXT idleTimerContext;
    WDFDEVICE wdfDevice = NULL;
    WDF_TIMER_CONFIG idleTimerConfig;
    WDF_OBJECT_ATTRIBUTES idleTimerAttributes;
    WDF_WORKITEM_CONFIG workConfig;
    WDF_OBJECT_ATTRIBUTES workAttributes;
    PAV_WORK_CONTEXT workContext;
    HANDLE diagnosticKey = NULL;
    HANDLE conversionThread = NULL;
    OBJECT_ATTRIBUTES threadAttributes;
    NTSTATUS threadStatus;
    NTSTATUS status;

    WCHAR hardwareIds[128]={0};
    ULONG actual=0;
    status=IoGetDeviceProperty(Device->PhysicalDeviceObject,DevicePropertyHardwareID,
                               sizeof(hardwareIds)-sizeof(WCHAR),hardwareIds,&actual);
    if (!NT_SUCCESS(status)) return status;
    UCHAR rear=(_wcsicmp(hardwareIds,L"ROOT\\ELISH_CAMERA_REAR")==0);
    if (_wcsicmp(hardwareIds,L"ROOT\\ELISH_CAMERA_DEPTH")==0) rear=CAMERA_DEPTH;
    if (!rear && _wcsicmp(hardwareIds,L"ROOT\\ELISH_CAMERA_AVSTREAM")!=0)
        return STATUS_NO_SUCH_DEVICE;
    avContext = (PAV_DEVICE_CONTEXT)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*avContext), AV_POOL_TAG);
    if (avContext == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(avContext, sizeof(*avContext));
    avContext->Rear = rear;
    avContext->KsDevice = Device;
    /* Establish the KS factory before adding the WDF miniport wrapper. */
    const KSFILTER_DESCRIPTOR *descriptor=rear && g_LegacyFrontOnly ?
        &AvModernFilterDescriptor : &AvFilterDescriptor;
    KsAcquireDevice(Device);
    status=KsCreateFilterFactory(Device->FunctionalDeviceObject,descriptor,
        NULL,NULL,0,NULL,NULL,&avContext->FilterFactory);
    KsReleaseDevice(Device);
    if (!NT_SUCCESS(status)) { ExFreePoolWithTag(avContext,AV_POOL_TAG); return status; }
    KeInitializeEvent(
        &avContext->ConversionWorkEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(
        &avContext->ConversionExitEvent, NotificationEvent, FALSE);
    InterlockedExchange(
        &avContext->DevicePowerState,
        (LONG)Device->DevicePowerState);
    KeInitializeEvent(&avContext->RgbReadDone, SynchronizationEvent, FALSE);
    status = IoOpenDeviceRegistryKey(
        Device->PhysicalDeviceObject,
        PLUGPLAY_REGKEY_DEVICE,
        KEY_SET_VALUE,
        &diagnosticKey);
    if (NT_SUCCESS(status)) {
        avContext->DiagnosticKey = diagnosticKey;
    }
    status = WdfDeviceMiniportCreate(
        g_AvWdfDriver,
        WDF_NO_OBJECT_ATTRIBUTES,
        Device->FunctionalDeviceObject,
        Device->NextDeviceObject,
        Device->PhysicalDeviceObject,
        &wdfDevice);
    if (!NT_SUCCESS(status)) {
        if (avContext->DiagnosticKey != NULL) {
            ZwClose(avContext->DiagnosticKey);
        }
        ExFreePoolWithTag(avContext, AV_POOL_TAG);
        return status;
    }

    status = ElishCameraBackendInitialize(wdfDevice,rear);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(wdfDevice);
        if (avContext->DiagnosticKey != NULL) {
            ZwClose(avContext->DiagnosticKey);
        }
        ExFreePoolWithTag(avContext, AV_POOL_TAG);
        return status;
    }
    avContext->RgbBuffer = (PULONG)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, AV_RGB_FRAME_BYTES, AV_POOL_TAG);
    if (avContext->RgbBuffer == NULL) {
        ElishCameraBackendCleanup(wdfDevice);
        WdfObjectDelete(wdfDevice);
        if (avContext->DiagnosticKey != NULL) {
            ZwClose(avContext->DiagnosticKey);
        }
        ExFreePoolWithTag(avContext, AV_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    avContext->CaptureBuffer = (PULONG)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, AV_RGB_FRAME_BYTES, AV_POOL_TAG);
    if (avContext->CaptureBuffer == NULL) {
        ExFreePoolWithTag(avContext->RgbBuffer, AV_POOL_TAG);
        avContext->RgbBuffer = NULL;
        ElishCameraBackendCleanup(wdfDevice);
        WdfObjectDelete(wdfDevice);
        if (avContext->DiagnosticKey != NULL) {
            ZwClose(avContext->DiagnosticKey);
        }
        ExFreePoolWithTag(avContext, AV_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    avContext->NoiseBuffer = (PULONG)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, AV_RGB_FRAME_BYTES, AV_POOL_TAG);
    if (avContext->NoiseBuffer == NULL) {
        ExFreePoolWithTag(avContext->CaptureBuffer, AV_POOL_TAG);
        avContext->CaptureBuffer = NULL;
        ExFreePoolWithTag(avContext->RgbBuffer, AV_POOL_TAG);
        avContext->RgbBuffer = NULL;
        ElishCameraBackendCleanup(wdfDevice);
        WdfObjectDelete(wdfDevice);
        if (avContext->DiagnosticKey != NULL) {
            ZwClose(avContext->DiagnosticKey);
        }
        ExFreePoolWithTag(avContext, AV_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    /*
     * The luma refinement pass needs a second colour grid, because the upscale
     * reads the refined copy while the native-detail path keeps the original,
     * plus the previous frame's refined luma for the temporal tap.  Neither is
     * required: without both the pipeline simply runs without the new pass.
     */
    avContext->RefineBuffer = (PULONG)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        AV_COLOR_WIDTH * AV_COLOR_HEIGHT * sizeof(ULONG),
        AV_POOL_TAG);
    avContext->LumaHistory = (PUSHORT)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        AV_COLOR_WIDTH * AV_COLOR_HEIGHT * sizeof(USHORT),
        AV_POOL_TAG);
    if (avContext->LumaHistory == NULL) {
        ExFreePoolWithTag(avContext->RefineBuffer, AV_POOL_TAG);
        avContext->RefineBuffer = NULL;
    } else {
        RtlZeroMemory(
            avContext->LumaHistory,
            AV_COLOR_WIDTH * AV_COLOR_HEIGHT * sizeof(USHORT));
    }
    avContext->RawBuffer = (PUSHORT)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, ISP_BYTES(avContext->Rear), AV_POOL_TAG);
    if (avContext->RawBuffer == NULL) {
        ExFreePoolWithTag(avContext->RefineBuffer, AV_POOL_TAG);
        avContext->RefineBuffer = NULL;
        ExFreePoolWithTag(avContext->LumaHistory, AV_POOL_TAG);
        avContext->LumaHistory = NULL;
        ExFreePoolWithTag(avContext->NoiseBuffer, AV_POOL_TAG);
        avContext->NoiseBuffer = NULL;
        ExFreePoolWithTag(avContext->CaptureBuffer, AV_POOL_TAG);
        avContext->CaptureBuffer = NULL;
        ExFreePoolWithTag(avContext->RgbBuffer, AV_POOL_TAG);
        avContext->RgbBuffer = NULL;
        ElishCameraBackendCleanup(wdfDevice);
        WdfObjectDelete(wdfDevice);
        if (avContext->DiagnosticKey != NULL) {
            ZwClose(avContext->DiagnosticKey);
        }
        ExFreePoolWithTag(avContext, AV_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    avContext->PendingRawBuffer = (PUSHORT)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, ISP_BYTES(avContext->Rear), AV_POOL_TAG);
    if (avContext->PendingRawBuffer == NULL) {
        ExFreePoolWithTag(avContext->RawBuffer, AV_POOL_TAG);
        avContext->RawBuffer = NULL;
        ExFreePoolWithTag(avContext->RefineBuffer, AV_POOL_TAG);
        avContext->RefineBuffer = NULL;
        ExFreePoolWithTag(avContext->LumaHistory, AV_POOL_TAG);
        avContext->LumaHistory = NULL;
        ExFreePoolWithTag(avContext->NoiseBuffer, AV_POOL_TAG);
        avContext->NoiseBuffer = NULL;
        ExFreePoolWithTag(avContext->CaptureBuffer, AV_POOL_TAG);
        avContext->CaptureBuffer = NULL;
        ExFreePoolWithTag(avContext->RgbBuffer, AV_POOL_TAG);
        avContext->RgbBuffer = NULL;
        ElishCameraBackendCleanup(wdfDevice);
        WdfObjectDelete(wdfDevice);
        if (avContext->DiagnosticKey != NULL) {
            ZwClose(avContext->DiagnosticKey);
        }
        ExFreePoolWithTag(avContext, AV_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    ExInitializeFastMutex(&avContext->RawQueueLock);
    /*
     * Keep startup neutral until the first validated sensor frame arrives.
     * The former diagnostic colour bars leaked into Camera during cold open.
     */
    {
        ULONG pixel;
        for (pixel = 0; pixel < AV_OUTPUT_WIDTH * AV_OUTPUT_HEIGHT; ++pixel) {
            avContext->RgbBuffer[pixel] = 0xFF000000UL;
            avContext->CaptureBuffer[pixel] = 0xFF000000UL;
            avContext->NoiseBuffer[pixel] = 0xFF000000UL;
        }
    }
    WDF_TIMER_CONFIG_INIT(
        &idleTimerConfig, AvBackendIdleTimerCallback);
    idleTimerConfig.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(
        &idleTimerAttributes, AV_IDLE_TIMER_CONTEXT);
    idleTimerAttributes.ParentObject = wdfDevice;
    idleTimerAttributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfTimerCreate(
        &idleTimerConfig,
        &idleTimerAttributes,
        &avContext->BackendIdleTimer);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(avContext->PendingRawBuffer, AV_POOL_TAG);
        avContext->PendingRawBuffer = NULL;
        ExFreePoolWithTag(avContext->RawBuffer, AV_POOL_TAG);
        avContext->RawBuffer = NULL;
        ExFreePoolWithTag(avContext->RefineBuffer, AV_POOL_TAG);
        avContext->RefineBuffer = NULL;
        ExFreePoolWithTag(avContext->LumaHistory, AV_POOL_TAG);
        avContext->LumaHistory = NULL;
        ExFreePoolWithTag(avContext->NoiseBuffer, AV_POOL_TAG);
        avContext->NoiseBuffer = NULL;
        ExFreePoolWithTag(avContext->CaptureBuffer, AV_POOL_TAG);
        avContext->CaptureBuffer = NULL;
        ExFreePoolWithTag(avContext->RgbBuffer, AV_POOL_TAG);
        avContext->RgbBuffer = NULL;
        ElishCameraBackendCleanup(wdfDevice);
        WdfObjectDelete(wdfDevice);
        if (avContext->DiagnosticKey != NULL) {
            ZwClose(avContext->DiagnosticKey);
        }
        ExFreePoolWithTag(avContext, AV_POOL_TAG);
        return status;
    }
    idleTimerContext =
        AvGetIdleTimerContext(avContext->BackendIdleTimer);
    idleTimerContext->DeviceContext = avContext;
    WDF_WORKITEM_CONFIG_INIT(&workConfig, AvCaptureWorkItem);
    workConfig.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(
        &workAttributes, AV_WORK_CONTEXT);
    workAttributes.ParentObject = wdfDevice;
    status = WdfWorkItemCreate(
        &workConfig,
        &workAttributes,
        &avContext->CaptureWorkItem);
    if (!NT_SUCCESS(status)) {
        idleTimerContext->DeviceContext = NULL;
        WdfObjectDelete(avContext->BackendIdleTimer);
        avContext->BackendIdleTimer = NULL;
        ExFreePoolWithTag(avContext->PendingRawBuffer, AV_POOL_TAG);
        avContext->PendingRawBuffer = NULL;
        ExFreePoolWithTag(avContext->RawBuffer, AV_POOL_TAG);
        avContext->RawBuffer = NULL;
        ExFreePoolWithTag(avContext->RefineBuffer, AV_POOL_TAG);
        avContext->RefineBuffer = NULL;
        ExFreePoolWithTag(avContext->LumaHistory, AV_POOL_TAG);
        avContext->LumaHistory = NULL;
        ExFreePoolWithTag(avContext->NoiseBuffer, AV_POOL_TAG);
        avContext->NoiseBuffer = NULL;
        ExFreePoolWithTag(avContext->CaptureBuffer, AV_POOL_TAG);
        avContext->CaptureBuffer = NULL;
        ExFreePoolWithTag(avContext->RgbBuffer, AV_POOL_TAG);
        avContext->RgbBuffer = NULL;
        ElishCameraBackendCleanup(wdfDevice);
        WdfObjectDelete(wdfDevice);
        if (avContext->DiagnosticKey != NULL) {
            ZwClose(avContext->DiagnosticKey);
        }
        ExFreePoolWithTag(avContext, AV_POOL_TAG);
        return status;
    }
    workContext = AvGetWorkContext(avContext->CaptureWorkItem);
    workContext->DeviceContext = avContext;
    WDF_WORKITEM_CONFIG_INIT(&workConfig, AvConversionWorkItem);
    workConfig.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(
        &workAttributes, AV_WORK_CONTEXT);
    workAttributes.ParentObject = wdfDevice;
    status = WdfWorkItemCreate(
        &workConfig,
        &workAttributes,
        &avContext->ConversionWorkItem);
    if (!NT_SUCCESS(status)) {
        workContext->DeviceContext = NULL;
        WdfObjectDelete(avContext->CaptureWorkItem);
        avContext->CaptureWorkItem = NULL;
        idleTimerContext->DeviceContext = NULL;
        WdfObjectDelete(avContext->BackendIdleTimer);
        avContext->BackendIdleTimer = NULL;
        ExFreePoolWithTag(avContext->PendingRawBuffer, AV_POOL_TAG);
        avContext->PendingRawBuffer = NULL;
        ExFreePoolWithTag(avContext->RawBuffer, AV_POOL_TAG);
        avContext->RawBuffer = NULL;
        ExFreePoolWithTag(avContext->RefineBuffer, AV_POOL_TAG);
        avContext->RefineBuffer = NULL;
        ExFreePoolWithTag(avContext->LumaHistory, AV_POOL_TAG);
        avContext->LumaHistory = NULL;
        ExFreePoolWithTag(avContext->NoiseBuffer, AV_POOL_TAG);
        avContext->NoiseBuffer = NULL;
        ExFreePoolWithTag(avContext->CaptureBuffer, AV_POOL_TAG);
        avContext->CaptureBuffer = NULL;
        ExFreePoolWithTag(avContext->RgbBuffer, AV_POOL_TAG);
        avContext->RgbBuffer = NULL;
        ElishCameraBackendCleanup(wdfDevice);
        WdfObjectDelete(wdfDevice);
        if (avContext->DiagnosticKey != NULL) {
            ZwClose(avContext->DiagnosticKey);
        }
        ExFreePoolWithTag(avContext, AV_POOL_TAG);
        return status;
    }
    workContext = AvGetWorkContext(avContext->ConversionWorkItem);
    workContext->DeviceContext = avContext;
    InitializeObjectAttributes(
        &threadAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    InterlockedExchange(&avContext->ConversionThreadStopRequested, 0);
    InterlockedExchange(&avContext->ConversionThreadRunning, 1);
    threadStatus = PsCreateSystemThread(
        &conversionThread,
        THREAD_ALL_ACCESS,
        &threadAttributes,
        NULL,
        NULL,
        AvConversionThread,
        avContext);
    if (NT_SUCCESS(threadStatus)) {
        avContext->ConversionThreadHandle = conversionThread;
    } else {
        InterlockedExchange(&avContext->ConversionThreadRunning, 0);
    }
    InterlockedExchange(
        &avContext->LastCaptureStatus, (LONG)STATUS_NOT_SUPPORTED);
    AvWriteCaptureDiagnostics(avContext, 0);

    avContext->WdfDevice = wdfDevice;
    Device->Context = avContext;
    return STATUS_SUCCESS;
}

static NTSTATUS
AvDeviceStart(_In_ PKSDEVICE Device, _In_ PIRP Irp,
              _In_opt_ PCM_RESOURCE_LIST Translated,
              _In_opt_ PCM_RESOURCE_LIST Untranslated)
{
    PAV_DEVICE_CONTEXT context =
        Device != NULL ? (PAV_DEVICE_CONTEXT)Device->Context : NULL;

    UNREFERENCED_PARAMETER(Irp);
    UNREFERENCED_PARAMETER(Translated);
    UNREFERENCED_PARAMETER(Untranslated);
    if (context == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    NTSTATUS factoryStatus=KsFilterFactorySetDeviceClassesState(context->FilterFactory,TRUE);
    if (!NT_SUCCESS(factoryStatus)) return factoryStatus;
    factoryStatus=KsFilterFactoryUpdateCacheData(context->FilterFactory,NULL);
    if (!NT_SUCCESS(factoryStatus)) return factoryStatus;
    (VOID)AvPublishInterfaceProperties(context);
    AvWriteCaptureDiagnostics(
        context,
        (ULONG)InterlockedCompareExchange(
            &context->LastCaptureState, 0, 0));
    return STATUS_SUCCESS;
}

static VOID
AvCleanupDevice(_In_ PKSDEVICE Device)
{
    PAV_DEVICE_CONTEXT context =
        Device != NULL ? (PAV_DEVICE_CONTEXT)Device->Context : NULL;
    HANDLE conversionThread;

    if (context == NULL ||
        InterlockedExchange(&context->Cleaned, 1) != 0) {
        return;
    }
    InterlockedExchange(&context->Removing, 1);
    conversionThread = context->ConversionThreadHandle;
    if (conversionThread != NULL ||
        InterlockedCompareExchange(
            &context->ConversionThreadRunning, 0, 0) != 0) {
        InterlockedExchange(
            &context->ConversionThreadStopRequested, 1);
        KeSetEvent(
            &context->ConversionWorkEvent, IO_NO_INCREMENT, FALSE);
        (VOID)KeWaitForSingleObject(
            &context->ConversionExitEvent,
            Executive,
            KernelMode,
            FALSE,
            NULL);
    }
    context->ConversionThreadHandle = NULL;
    if (conversionThread != NULL) {
        (VOID)ZwClose(conversionThread);
    }
    if (context->BackendIdleTimer != NULL) {
        PAV_IDLE_TIMER_CONTEXT idleTimerContext =
            AvGetIdleTimerContext(context->BackendIdleTimer);

        WdfTimerStop(context->BackendIdleTimer, TRUE);
        idleTimerContext->DeviceContext = NULL;
        WdfObjectDelete(context->BackendIdleTimer);
        context->BackendIdleTimer = NULL;
    }
    if (context->CaptureWorkItem != NULL) {
        PAV_WORK_CONTEXT workContext =
            AvGetWorkContext(context->CaptureWorkItem);

        WdfWorkItemFlush(context->CaptureWorkItem);
        workContext->DeviceContext = NULL;
        WdfObjectDelete(context->CaptureWorkItem);
        context->CaptureWorkItem = NULL;
    }
    if (context->ConversionWorkItem != NULL) {
        PAV_WORK_CONTEXT workContext =
            AvGetWorkContext(context->ConversionWorkItem);

        WdfWorkItemFlush(context->ConversionWorkItem);
        workContext->DeviceContext = NULL;
        WdfObjectDelete(context->ConversionWorkItem);
        context->ConversionWorkItem = NULL;
    }
    if (context->PhotoRgb) { ExFreePoolWithTag(context->PhotoRgb,AV_POOL_TAG); context->PhotoRgb=NULL; }
    if (context->PhotoNv12) { ExFreePoolWithTag(context->PhotoNv12,AV_POOL_TAG); context->PhotoNv12=NULL; }
    if (context->RawBuffer != NULL) {
        ExFreePoolWithTag(context->RawBuffer, AV_POOL_TAG);
        context->RawBuffer = NULL;
    }
    if (context->PendingRawBuffer != NULL) {
        ExFreePoolWithTag(context->PendingRawBuffer, AV_POOL_TAG);
        context->PendingRawBuffer = NULL;
    }
    if (context->Nv12Storage != NULL) {
        ExFreePoolWithTag(context->Nv12Storage, AV_POOL_TAG);
        context->Nv12Storage = NULL;
    }
    if (context->RgbBuffer != NULL) {
        ExFreePoolWithTag(context->RgbBuffer, AV_POOL_TAG);
        context->RgbBuffer = NULL;
    }
    if (context->CaptureBuffer != NULL) {
        ExFreePoolWithTag(context->CaptureBuffer, AV_POOL_TAG);
        context->CaptureBuffer = NULL;
    }
    if (context->RefineBuffer != NULL) {
        ExFreePoolWithTag(context->RefineBuffer, AV_POOL_TAG);
        context->RefineBuffer = NULL;
    }
    if (context->LumaHistory != NULL) {
        ExFreePoolWithTag(context->LumaHistory, AV_POOL_TAG);
        context->LumaHistory = NULL;
    }
    if (context->NoiseBuffer != NULL) {
        ExFreePoolWithTag(context->NoiseBuffer, AV_POOL_TAG);
        context->NoiseBuffer = NULL;
    }
    if (context->WdfDevice != NULL) {
        ElishCameraBackendCleanup(context->WdfDevice);
        WdfObjectDelete(context->WdfDevice);
        context->WdfDevice = NULL;
    }
    if (context->DiagnosticKey != NULL) {
        ZwClose(context->DiagnosticKey);
        context->DiagnosticKey = NULL;
    }
    Device->Context = NULL;
    ExFreePoolWithTag(context, AV_POOL_TAG);
}

static VOID
AvDeviceRemove(_In_ PKSDEVICE Device, _In_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(Irp);
    AvCleanupDevice(Device);
}

static VOID
AvDeviceSurpriseRemoval(_In_ PKSDEVICE Device, _In_ PIRP Irp)
{
    PAV_DEVICE_CONTEXT context =
        Device != NULL ? (PAV_DEVICE_CONTEXT)Device->Context : NULL;

    UNREFERENCED_PARAMETER(Irp);
    if (context != NULL) {
        InterlockedExchange(&context->Removing, 1);
    }
}

static VOID
AvDeviceSetPower(_In_ PKSDEVICE Device,
                 _In_ PIRP Irp,
                 _In_ DEVICE_POWER_STATE To,
                 _In_ DEVICE_POWER_STATE From)
{
    PAV_DEVICE_CONTEXT context =
        Device != NULL ? (PAV_DEVICE_CONTEXT)Device->Context : NULL;

    UNREFERENCED_PARAMETER(Irp);
    if (context == NULL) {
        return;
    }
    InterlockedIncrement(&context->SetPowerCount);
    InterlockedExchange(&context->LastPowerFrom, (LONG)From);
    InterlockedExchange(&context->LastPowerTo, (LONG)To);
    InterlockedExchange(&context->DevicePowerState, (LONG)To);
    AvWriteCaptureDiagnostics(
        context,
        (ULONG)InterlockedCompareExchange(
            &context->LastCaptureState, 0, 0));
}

static NTSTATUS
AvPinCreate(_In_ PKSPIN Pin, _In_ PIRP Irp)
{
    PKSDEVICE ksDevice = KsPinGetDevice(Pin);
    PAV_DEVICE_CONTEXT deviceContext;
    PAV_PIN_CONTEXT pinContext;
    PAV_TIMER_CONTEXT timerContext;
    WDF_TIMER_CONFIG timerConfig;
    WDF_OBJECT_ATTRIBUTES attributes;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Irp);
    if (ksDevice == NULL || ksDevice->Context == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    deviceContext = (PAV_DEVICE_CONTEXT)ksDevice->Context;
    if (InterlockedCompareExchange(&deviceContext->Removing, 0, 0) != 0) {
        return STATUS_DELETE_PENDING;
    }

    pinContext = (PAV_PIN_CONTEXT)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(*pinContext), AV_POOL_TAG);
    if (pinContext == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(pinContext, sizeof(*pinContext));
    pinContext->Still=Pin->Id==AV_PIN_STILL;
    if (pinContext->Still && !deviceContext->PhotoRgb) {
        deviceContext->PhotoRgb=ExAllocatePool2(POOL_FLAG_NON_PAGED,AV_RGB_FRAME_BYTES,AV_POOL_TAG);
        deviceContext->PhotoNv12=ExAllocatePool2(POOL_FLAG_NON_PAGED,AV_NV12_BYTES,AV_POOL_TAG);
        if (!deviceContext->PhotoRgb || !deviceContext->PhotoNv12) {
            if (deviceContext->PhotoRgb) ExFreePoolWithTag(deviceContext->PhotoRgb,AV_POOL_TAG);
            if (deviceContext->PhotoNv12) ExFreePoolWithTag(deviceContext->PhotoNv12,AV_POOL_TAG);
            deviceContext->PhotoRgb=NULL; deviceContext->PhotoNv12=NULL;
            ExFreePoolWithTag(pinContext,AV_POOL_TAG); return STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    pinContext->Pin = Pin;
    pinContext->Device = deviceContext;
    pinContext->OutputNv12 = Pin->ConnectionFormat != NULL &&
        IsEqualGUIDAligned(&Pin->ConnectionFormat->SubFormat, &AvSubtypeNv12);
    if (pinContext->OutputNv12 && !deviceContext->Nv12Storage) {
        PUCHAR storage = (PUCHAR)ExAllocatePool2(
            POOL_FLAG_NON_PAGED, 2 * AV_NV12_BYTES, AV_POOL_TAG);
        if (!storage) {
            ExFreePoolWithTag(pinContext, AV_POOL_TAG);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (InterlockedCompareExchangePointer((PVOID volatile *)&deviceContext->Nv12Storage,
                                              storage, NULL) != NULL)
            ExFreePoolWithTag(storage, AV_POOL_TAG);
    }
    pinContext->OutputRgb24 =
        Pin->ConnectionFormat != NULL &&
        IsEqualGUIDAligned(&Pin->ConnectionFormat->SubFormat,
                           &AvSubtypeRgb24) ? TRUE : FALSE;

    WDF_TIMER_CONFIG_INIT_PERIODIC(
        &timerConfig, AvTimerCallback, AV_TIMER_PERIOD_MS);
    timerConfig.AutomaticSerialization = FALSE;
    timerConfig.UseHighResolutionTimer = WdfTrue;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(
        &attributes, AV_TIMER_CONTEXT);
    attributes.ParentObject = deviceContext->WdfDevice;
    status = WdfTimerCreate(
        &timerConfig, &attributes, &pinContext->Timer);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(pinContext, AV_POOL_TAG);
        return status;
    }
    timerContext = AvGetTimerContext(pinContext->Timer);
    timerContext->PinContext = pinContext;

    Pin->StreamHeaderSize = sizeof(KSSTREAM_HEADER) + sizeof(KS_FRAME_INFO);
    Pin->Context = pinContext;
    InterlockedExchange(
        &deviceContext->PinCreateProcessId,
        (LONG)HandleToULong(PsGetCurrentProcessId()));
    InterlockedExchange(
        &deviceContext->PinCreateThreadId,
        (LONG)HandleToULong(PsGetCurrentThreadId()));
    InterlockedIncrement(&deviceContext->PinCreateCount);
    if (InterlockedIncrement(&deviceContext->ActivePinCount) == 1) {
        InterlockedExchange(&deviceContext->Nv12Active, pinContext->OutputNv12);
        InterlockedIncrement(&deviceContext->Session);
        InterlockedExchange(&deviceContext->RawSignature,0);
        /* Never expose the previous session's final frame on a new open. */
        InterlockedExchange(&deviceContext->PublishedReal, 0);
        InterlockedExchange(&deviceContext->CaptureAttempted, 0);
        InterlockedExchange(
            &deviceContext->LastCaptureStatus,
            (LONG)STATUS_NOT_SUPPORTED);
    }
    if (pinContext->OutputNv12) InterlockedExchange(&deviceContext->Nv12Active,1);
    if (deviceContext->BackendIdleTimer != NULL) {
        if (WdfTimerStop(
                deviceContext->BackendIdleTimer, TRUE)) {
            InterlockedIncrement(
                &deviceContext->BackendIdleCancelCount);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
AvPinClose(_In_ PKSPIN Pin, _In_ PIRP Irp)
{
    PAV_PIN_CONTEXT pinContext = (PAV_PIN_CONTEXT)Pin->Context;

    UNREFERENCED_PARAMETER(Irp);
    if (pinContext == NULL) {
        return STATUS_SUCCESS;
    }
    if (InterlockedExchange(&pinContext->Running,0)) InterlockedDecrement(&pinContext->Device->RunningPins);
    if (pinContext->Still) { InterlockedExchange(&pinContext->Device->StillRunning,0); InterlockedExchange(&pinContext->Device->PhotoState,0); }
    if (pinContext->Timer != NULL) {
        WdfTimerStop(pinContext->Timer, TRUE);
    }
    if (pinContext->Timer != NULL) {
        PAV_TIMER_CONTEXT timerContext =
            AvGetTimerContext(pinContext->Timer);

        timerContext->PinContext = NULL;
        WdfObjectDelete(pinContext->Timer);
        pinContext->Timer = NULL;
    }
    if (pinContext->Device != NULL) {
        PAV_DEVICE_CONTEXT device = pinContext->Device;
        ULONG captureState = (ULONG)InterlockedCompareExchange(
            &device->LastCaptureState, 0, 0);

        InterlockedIncrement(&device->PinCloseCount);
        if (InterlockedDecrement(&device->ActivePinCount) == 0 &&
            device->BackendIdleTimer != NULL) {
            InterlockedIncrement(&device->Session);
            InterlockedIncrement(
                &device->BackendIdleScheduleCount);
            WdfTimerStart(
                device->BackendIdleTimer,
                WDF_REL_TIMEOUT_IN_MS(
                    AV_BACKEND_IDLE_HOLD_MS));
        }
        AvWriteCaptureDiagnostics(device, captureState);
    }
    Pin->Context = NULL;
    ExFreePoolWithTag(pinContext, AV_POOL_TAG);
    return STATUS_SUCCESS;
}

static NTSTATUS
AvPinSetDataFormat(_In_ PKSPIN Pin,
                   _In_opt_ PKSDATAFORMAT OldFormat,
                   _In_opt_ PKSMULTIPLE_ITEM OldAttributes,
                   _In_ const KSDATARANGE *DataRange,
                   _In_opt_ const KSATTRIBUTE_LIST *Attributes)
{
    PAV_PIN_CONTEXT pinContext =
        Pin != NULL ? (PAV_PIN_CONTEXT)Pin->Context : NULL;
    PAV_DEVICE_CONTEXT device =
        pinContext != NULL ? pinContext->Device : NULL;
    PKS_DATAFORMAT_VIDEOINFOHEADER connection;
    BOOLEAN outputRgb24, outputNv12;
    ULONG requiredBytes;
    USHORT requiredBits;
    NTSTATUS status = STATUS_NO_MATCH;
    /* Format negotiation precedes pin creation; retain diagnostics for rejected
     * connection formats too, when Pin->Context has not yet been allocated. */
    if (!device && Pin) {
        PKSDEVICE k=KsPinGetDevice(Pin);
        if (k) device=k->Context;
    }

    UNREFERENCED_PARAMETER(OldFormat);
    UNREFERENCED_PARAMETER(OldAttributes);
    UNREFERENCED_PARAMETER(Attributes);

    UNREFERENCED_PARAMETER(DataRange);
    if (device != NULL) {
        InterlockedIncrement(&device->SetDataFormatCount);
    }
    if (Pin == NULL || Pin->ConnectionFormat == NULL ||
        Pin->ConnectionFormat->FormatSize <
            sizeof(KS_DATAFORMAT_VIDEOINFOHEADER) ||
        !IsEqualGUIDAligned(&Pin->ConnectionFormat->MajorFormat,
                            &KSDATAFORMAT_TYPE_VIDEO) ||
        (!IsEqualGUIDAligned(&Pin->ConnectionFormat->SubFormat,
                             &AvSubtypeRgb32) &&
         !IsEqualGUIDAligned(&Pin->ConnectionFormat->SubFormat, &AvSubtypeNv12) &&
         !IsEqualGUIDAligned(&Pin->ConnectionFormat->SubFormat,
                             &AvSubtypeRgb24)) ||
        !IsEqualGUIDAligned(&Pin->ConnectionFormat->Specifier,
                            &KSDATAFORMAT_SPECIFIER_VIDEOINFO)) {
        if (device != NULL) {
            InterlockedExchange(
                &device->LastSetDataFormatStatus, (LONG)status);
        }
        return status;
    }
    connection =
        (PKS_DATAFORMAT_VIDEOINFOHEADER)Pin->ConnectionFormat;
    outputRgb24 =
        IsEqualGUIDAligned(&Pin->ConnectionFormat->SubFormat,
                           &AvSubtypeRgb24);
    outputNv12 = IsEqualGUIDAligned(&Pin->ConnectionFormat->SubFormat, &AvSubtypeNv12);
    requiredBytes = outputNv12 ? AV_NV12_BYTES :
        (outputRgb24 ? AV_RGB24_FRAME_BYTES : AV_RGB_FRAME_BYTES);
    requiredBits = outputNv12 ? 12 : (outputRgb24 ? 24 : 32);
    if (device != NULL) {
        InterlockedExchange(
            &device->LastFormatWidth,
            connection->VideoInfoHeader.bmiHeader.biWidth);
        InterlockedExchange(
            &device->LastFormatHeight,
            connection->VideoInfoHeader.bmiHeader.biHeight);
        InterlockedExchange(
            &device->LastFormatIntervalLow,
            (LONG)connection->VideoInfoHeader.AvgTimePerFrame);
        InterlockedExchange(
            &device->LastFormatIntervalHigh,
            (LONG)(
                (ULONGLONG)
                    connection->VideoInfoHeader.AvgTimePerFrame >>
                32));
    }
    if (connection->VideoInfoHeader.bmiHeader.biSize !=
            sizeof(KS_BITMAPINFOHEADER) ||
        connection->VideoInfoHeader.bmiHeader.biWidth !=
            (LONG)AV_OUTPUT_WIDTH ||
        connection->VideoInfoHeader.bmiHeader.biHeight !=
            (LONG)AV_OUTPUT_HEIGHT ||
        connection->VideoInfoHeader.bmiHeader.biPlanes != 1 ||
        connection->VideoInfoHeader.bmiHeader.biBitCount != requiredBits ||
        connection->VideoInfoHeader.bmiHeader.biCompression !=
            (outputNv12 ? AV_NV12_FOURCC : KS_BI_RGB) ||
        (pinContext && (pinContext->OutputNv12 != outputNv12 ||
                        pinContext->OutputRgb24 != outputRgb24)) ||
        connection->VideoInfoHeader.bmiHeader.biSizeImage <
            requiredBytes) {
        if (device != NULL) {
            InterlockedExchange(
                &device->LastSetDataFormatStatus, (LONG)status);
        }
        return status;
    }
    status = STATUS_SUCCESS;
    if (device != NULL) {
        InterlockedExchange(
            &device->LastSetDataFormatStatus, (LONG)status);
    }
    return status;
}

static NTSTATUS
AvPinSetState(_In_ PKSPIN Pin, _In_ KSSTATE To, _In_ KSSTATE From)
{
    PAV_PIN_CONTEXT context = (PAV_PIN_CONTEXT)Pin->Context;

    if (context == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }
    if (context->Device != NULL) {
        InterlockedIncrement(&context->Device->PinStateChangeCount);
        InterlockedExchange(
            &context->Device->LastKsStateFrom, (LONG)From);
        InterlockedExchange(
            &context->Device->LastKsStateTo, (LONG)To);
    }
    if (To != KSSTATE_RUN) {
        if (context->Device != NULL) {
            InterlockedIncrement(&context->Device->NonRunCount);
        }
        if (InterlockedExchange(&context->Running,0)) InterlockedDecrement(&context->Device->RunningPins);
        if (context->Still) { InterlockedExchange(&context->Device->StillRunning,0); InterlockedExchange(&context->Device->PhotoState,0); }
        if (context->Timer != NULL) {
            WdfTimerStop(
                context->Timer,
                KeGetCurrentIrql() == PASSIVE_LEVEL ? TRUE : FALSE);
        }
    } else {
        if (context->Device != NULL) {
            InterlockedIncrement(&context->Device->RunCount);
            InterlockedExchange(
                &context->Device->RunProcessId,
                (LONG)HandleToULong(PsGetCurrentProcessId()));
            InterlockedExchange(
                &context->Device->RunThreadId,
                (LONG)HandleToULong(PsGetCurrentThreadId()));
            InterlockedExchange(
                &context->Device->CaptureAttempted, 1);
            InterlockedExchange(
                &context->LastDeliveredGeneration,
                InterlockedCompareExchange(
                    &context->Device->PublishedGeneration, 0, 0));
        }
        InterlockedExchange(&context->RefreshTick, 0);
        InterlockedExchange(&context->FrameReady, 1);
        if (!InterlockedExchange(&context->Running,1)) InterlockedIncrement(&context->Device->RunningPins);
        if (context->Still) InterlockedExchange(&context->Device->StillRunning,1);
        WdfTimerStart(context->Timer, WDF_REL_TIMEOUT_IN_MS(1));
        if (context->Device != NULL &&
            context->Device->CaptureWorkItem != NULL &&
            InterlockedCompareExchange(
                &context->Device->RefreshQueued, 1, 0) == 0) {
            InterlockedIncrement(
                &context->Device->RefreshQueueCount);
            context->Device->CaptureSession=context->Device->Session;
            WdfWorkItemEnqueue(
                context->Device->CaptureWorkItem);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
AvRunCapture(_In_ PAV_DEVICE_CONTEXT device)
{
    LARGE_INTEGER frequency;
    LARGE_INTEGER started;
    LARGE_INTEGER stopped;
    ULONGLONG elapsedTicks;
    ULONGLONG elapsedUs;
    LONG previousMaximum;
    NTSTATUS status;

    if (device == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (InterlockedCompareExchange(
            &device->ActivePinCount, 0, 0) == 0) {
        InterlockedExchange(&device->CaptureState, 4);
        InterlockedExchange(
            &device->LastCaptureStatus, (LONG)STATUS_CANCELLED);
        return STATUS_CANCELLED;
    }
    if (InterlockedCompareExchange(&device->Removing, 0, 0) != 0) {
        InterlockedExchange(&device->CaptureState, 3);
        return STATUS_DELETE_PENDING;
    }
    if (InterlockedCompareExchange(
            &device->HardwareCaptureInProgress, 1, 0) != 0) {
        InterlockedExchange(
            &device->LastCaptureStatus, (LONG)STATUS_DEVICE_BUSY);
        AvWriteCaptureDiagnostics(
            device,
            (ULONG)InterlockedCompareExchange(
                &device->CaptureState, 0, 0));
        return STATUS_DEVICE_BUSY;
    }
    if (InterlockedCompareExchange(
            &device->ActivePinCount, 0, 0) == 0) {
        InterlockedExchange(
            &device->HardwareCaptureInProgress, 0);
        InterlockedExchange(&device->CaptureState, 4);
        InterlockedExchange(
            &device->LastCaptureStatus, (LONG)STATUS_CANCELLED);
        return STATUS_CANCELLED;
    }
    InterlockedExchange(
        &device->CaptureProcessId,
        (LONG)HandleToULong(PsGetCurrentProcessId()));
    InterlockedExchange(
        &device->CaptureThreadId,
        (LONG)HandleToULong(PsGetCurrentThreadId()));
    InterlockedExchange(
        &device->CaptureIrql,
        (LONG)KeGetCurrentIrql());

    InterlockedExchange(&device->RawCopyAccepted, 0);
    /*
     * Keep the last accepted RGB frame visible while a refresh is in
     * progress.  A failed refresh must never replace a known-good picture
     * with an unverified frame.
     */
    InterlockedExchange(
        &device->LastCaptureStatus, (LONG)STATUS_PENDING);
    started = KeQueryPerformanceCounter(&frequency);
    BOOLEAN photo=InterlockedCompareExchange(&device->PhotoState,2,1)==1;
    BOOLEAN lamp=FALSE;
    if (photo && device->Rear==1 && (device->FlashMode==KSCAMERA_EXTENDEDPROP_FLASH_ON ||
        (device->FlashMode==KSCAMERA_EXTENDEDPROP_FLASH_AUTO && device->RgbMean<64))) {
        status=AvPhotoLamp(900); device->PhotoFlashStatus=status; lamp=NT_SUCCESS(status);
        if (lamp) {
            LARGE_INTEGER settle; settle.QuadPart=-1200000;
            KeDelayExecutionThread(KernelMode,FALSE,&settle);
        }
    }
    device->CapturePhoto=photo;
    if (photo) InterlockedCompareExchange(&device->PhotoState,3,2);
    status = ElishCameraBackendCapture(device->WdfDevice,AvFrontRawConsumer,device);
    device->CapturePhoto=0;
    if (lamp) (VOID)AvPhotoLamp(0);
    if (photo && !NT_SUCCESS(status)) InterlockedExchange(&device->PhotoState,0);
    stopped = KeQueryPerformanceCounter(NULL);
    elapsedTicks = (ULONGLONG)(stopped.QuadPart - started.QuadPart);
    elapsedUs = frequency.QuadPart > 0 ?
        (elapsedTicks * 1000000ULL) /
            (ULONGLONG)frequency.QuadPart :
        0;
    if (elapsedUs > MAXLONG) {
        elapsedUs = MAXLONG;
    }
    InterlockedExchange(
        &device->LastCaptureDurationUs, (LONG)elapsedUs);
    previousMaximum = InterlockedCompareExchange(
        &device->MaximumCaptureDurationUs, 0, 0);
    while ((LONG)elapsedUs > previousMaximum) {
        LONG observed = InterlockedCompareExchange(
            &device->MaximumCaptureDurationUs,
            (LONG)elapsedUs,
            previousMaximum);
        if (observed == previousMaximum) {
            break;
        }
        previousMaximum = observed;
    }
    if (NT_SUCCESS(status)) {
        InterlockedExchange(&device->CaptureState, 2);
    } else {
        InterlockedExchange(&device->CaptureState, 3);
    }
    InterlockedExchange(&device->LastCaptureStatus, (LONG)status);
    InterlockedExchange(&device->HardwareCaptureInProgress, 0);
    if (!NT_SUCCESS(status)) {
        AvWriteCaptureDiagnostics(
            device,
            (ULONG)InterlockedCompareExchange(
                &device->CaptureState, 0, 0));
    }
    return status;
}

VOID
AvCaptureWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PAV_WORK_CONTEXT workContext = AvGetWorkContext(WorkItem);
    PAV_DEVICE_CONTEXT device;
    NTSTATUS status;

    if (workContext == NULL || workContext->DeviceContext == NULL) {
        return;
    }
    device = (PAV_DEVICE_CONTEXT)workContext->DeviceContext;
    if (device != NULL &&
        InterlockedCompareExchange(&device->Removing, 0, 0) == 0 &&
        InterlockedCompareExchange(&device->ActivePinCount, 0, 0) != 0 &&
        device->CaptureSession==device->Session && device->RunningPins>0) {
        InterlockedIncrement(&device->RefreshStartCount);
        InterlockedExchange(&device->CaptureState, 1);
        status = AvRunCapture(device);
        InterlockedExchange(&device->LastRefreshStatus, (LONG)status);
        if (NT_SUCCESS(status)) {
            InterlockedIncrement(&device->RefreshSuccessCount);
            InterlockedExchange(&device->RefreshFailureStreak, 0);
        } else {
            InterlockedIncrement(&device->RefreshFailureCount);
            InterlockedIncrement(&device->RefreshFailureStreak);
            AvWriteCaptureDiagnostics(
                device,
                (ULONG)InterlockedCompareExchange(
                    &device->CaptureState, 0, 0));
        }
    }
    InterlockedExchange(&device->RefreshQueued, 0);
    if (InterlockedCompareExchange(&device->Removing, 0, 0) == 0 &&
        InterlockedCompareExchange(&device->ActivePinCount, 0, 0) == 0 &&
        InterlockedCompareExchange(
            &device->HardwareCaptureInProgress, 0, 0) == 0 &&
        device->WdfDevice != NULL &&
        device->BackendIdleTimer != NULL) {
        /*
         * Close and capture-work callbacks used to issue two concurrent STOP
         * requests.  Route all idle release through the cancellable timer so
         * a quick reopen can retain the live sensor session safely.
         */
        InterlockedIncrement(&device->BackendIdleScheduleCount);
        WdfTimerStart(
            device->BackendIdleTimer,
            WDF_REL_TIMEOUT_IN_MS(AV_BACKEND_IDLE_HOLD_MS));
    }
}

VOID
AvTimerCallback(_In_ WDFTIMER Timer)
{
    PAV_TIMER_CONTEXT timerContext = AvGetTimerContext(Timer);
    PAV_PIN_CONTEXT pinContext = timerContext->PinContext;
    PAV_DEVICE_CONTEXT device;
    LONG refreshTick;

    if (pinContext == NULL || pinContext->Device == NULL) {
        return;
    }
    device = pinContext->Device;
    InterlockedIncrement(&device->TimerTickCount);
    refreshTick = InterlockedIncrement(&pinContext->RefreshTick);
    if (refreshTick >= AV_REFRESH_TICKS) {
        InterlockedExchange(&pinContext->RefreshTick, 0);
        if (InterlockedCompareExchange(
                &pinContext->Running, 0, 0) != 0 &&
            InterlockedCompareExchange(
                &pinContext->FrameReady, 0, 0) != 0) {
            KsPinAttemptProcessing(pinContext->Pin, TRUE);
        }
    }
    if (InterlockedCompareExchange(&pinContext->Running, 0, 0) == 0 ||
        InterlockedCompareExchange(&device->CaptureAttempted, 0, 0) == 0) {
        return;
    }

    if (InterlockedCompareExchange(
            &device->CaptureState, 0, 0) == 1 ||
        device->CaptureWorkItem == NULL ||
        InterlockedCompareExchange(
            &device->RefreshQueued, 1, 0) != 0) {
        InterlockedIncrement(&device->RefreshSkipCount);
        return;
    }
    if (InterlockedCompareExchange(
            &device->RefreshFailureStreak, 0, 0) >=
            AV_REFRESH_FAIL_LIMIT &&
        (InterlockedCompareExchange(
            &device->TimerTickCount, 0, 0) %
            AV_REFRESH_RECOVERY_TICKS) != 0) {
        InterlockedExchange(&device->RefreshQueued, 0);
        InterlockedIncrement(&device->RefreshSkipCount);
        return;
    }
    InterlockedIncrement(&device->RefreshQueueCount);
    device->CaptureSession=device->Session;
    WdfWorkItemEnqueue(device->CaptureWorkItem);
}

static NTSTATUS
AvPinProcess(_In_ PKSPIN Pin)
{
    PAV_PIN_CONTEXT pinContext = (PAV_PIN_CONTEXT)Pin->Context;
    PAV_DEVICE_CONTEXT device;
    PULONG rgbBuffer;
    PKSSTREAM_POINTER streamPointer;
    LARGE_INTEGER performanceFrequency;
    LARGE_INTEGER performanceTime;
    ULONGLONG presentationTime;
    ULONG outputBytes;

    if (pinContext == NULL ||
        InterlockedCompareExchange(&pinContext->Running, 0, 0) == 0 ||
        InterlockedCompareExchange(&pinContext->FrameReady, 0, 0) == 0) {
        return STATUS_PENDING;
    }
    device = pinContext->Device;
    if (device == NULL) {
        return STATUS_PENDING;
    }
    if (pinContext->Still && device->PhotoState!=4) return STATUS_PENDING;
    if (!pinContext->Still && InterlockedCompareExchange(&device->PublishedReal, 0, 0) == 0) {
        return STATUS_PENDING;
    }
    if (!pinContext->Still && InterlockedCompareExchange(
            &device->PublishedGeneration, 0, 0) <=
        InterlockedCompareExchange(
            &pinContext->LastDeliveredGeneration, 0, 0)) {
        return STATUS_PENDING;
    }
    InterlockedIncrement(&device->ProcessCallCount);
    outputBytes = pinContext->OutputNv12 ? AV_NV12_BYTES :
        (pinContext->OutputRgb24 ? AV_RGB24_FRAME_BYTES : AV_RGB_FRAME_BYTES);

    streamPointer = KsPinGetLeadingEdgeStreamPointer(
        Pin, KSSTREAM_POINTER_STATE_LOCKED);
    if (streamPointer == NULL) {
        InterlockedIncrement(&device->NoStreamPointerCount);
        return STATUS_PENDING;
    }
    if (streamPointer->StreamHeader == NULL ||
        streamPointer->StreamHeader->Data == NULL ||
        streamPointer->StreamHeader->FrameExtent <
            outputBytes ||
        streamPointer->OffsetOut.Remaining <
            outputBytes) {
        InterlockedIncrement(&device->BufferTooSmallCount);
        KsStreamPointerUnlock(streamPointer, FALSE);
        return STATUS_BUFFER_TOO_SMALL;
    }

    if (InterlockedCompareExchange(&device->Publishing,1,0)!=0) {
        KsStreamPointerUnlock(streamPointer,FALSE);
        return STATUS_PENDING;
    }
    LONG generation=device->PublishedGeneration;
    rgbBuffer=pinContext->Still ? device->PhotoRgb : device->RgbBuffer;
    if (!rgbBuffer || (!pinContext->Still && ((pinContext->OutputNv12 && !device->PublishedNv12) ||
        device->PublishedSession!=device->Session || generation==pinContext->LastDeliveredGeneration))) {
        InterlockedExchange(&device->Publishing,0);
        KeSetEvent(&device->RgbReadDone,IO_NO_INCREMENT,FALSE);
        KsStreamPointerUnlock(streamPointer,FALSE);
        return STATUS_PENDING;
    }
    if (pinContext->OutputNv12) {
        RtlCopyMemory(streamPointer->StreamHeader->Data, pinContext->Still ? device->PhotoNv12 : device->PublishedNv12, outputBytes);
    } else if (pinContext->OutputRgb24) {
        PUCHAR destination = (PUCHAR)streamPointer->StreamHeader->Data;
        ULONG pixelIndex;

        for (pixelIndex = 0;
             pixelIndex < AV_OUTPUT_WIDTH * AV_OUTPUT_HEIGHT;
             ++pixelIndex) {
            ULONG pixel = rgbBuffer[pixelIndex];
            *destination++ = (UCHAR)pixel;
            *destination++ = (UCHAR)(pixel >> 8);
            *destination++ = (UCHAR)(pixel >> 16);
        }
    } else {
        RtlCopyMemory(
            streamPointer->StreamHeader->Data,
            rgbBuffer,
            AV_RGB_FRAME_BYTES);
    }
    InterlockedExchange(&pinContext->LastDeliveredGeneration,generation);
    InterlockedExchange(&device->Publishing,0);
    KeSetEvent(&device->RgbReadDone,IO_NO_INCREMENT,FALSE);
    streamPointer->StreamHeader->DataUsed = outputBytes;
    streamPointer->StreamHeader->Duration = AV_FRAME_INTERVAL;
    streamPointer->StreamHeader->OptionsFlags =
        KSSTREAM_HEADER_OPTIONSF_TIMEVALID |
        KSSTREAM_HEADER_OPTIONSF_DURATIONVALID |
        KSSTREAM_HEADER_OPTIONSF_SPLICEPOINT;
    performanceTime =
        KeQueryPerformanceCounter(&performanceFrequency);
    presentationTime = KSCONVERT_PERFORMANCE_TIME(
        performanceFrequency.QuadPart,
        performanceTime);
    streamPointer->StreamHeader->PresentationTime.Time =
        (LONGLONG)presentationTime;
    streamPointer->StreamHeader->PresentationTime.Numerator = 1;
    streamPointer->StreamHeader->PresentationTime.Denominator = 1;
    InterlockedExchange(
        &device->LastFrameExtent,
        (LONG)streamPointer->StreamHeader->FrameExtent);
    InterlockedExchange(
        &device->LastFrameDataUsed,
        (LONG)streamPointer->StreamHeader->DataUsed);
    InterlockedExchange(
        &device->LastFrameOptions,
        (LONG)streamPointer->StreamHeader->OptionsFlags);
    InterlockedExchange(
        &device->LastOffsetRemaining,
        (LONG)streamPointer->OffsetOut.Remaining);
    InterlockedExchange(
        &device->LastHeaderDataMatchesOffset,
        streamPointer->StreamHeader->Data ==
            streamPointer->OffsetOut.Data ? 1 : 0);
    InterlockedExchange(
        &device->LastPresentationLow,
        (LONG)presentationTime);
    InterlockedExchange(
        &device->LastPresentationHigh,
        (LONG)(presentationTime >> 32));
    pinContext->FrameNumber += 1;
    if (streamPointer->StreamHeader->Size >=
        sizeof(KSSTREAM_HEADER) + sizeof(KS_FRAME_INFO)) {
        PKS_FRAME_INFO frameInfo =
            (PKS_FRAME_INFO)(streamPointer->StreamHeader + 1);
        RtlZeroMemory(frameInfo, sizeof(*frameInfo));
        frameInfo->ExtendedHeaderSize = sizeof(*frameInfo);
        frameInfo->dwFrameFlags = KS_VIDEO_FLAG_FRAME;
        frameInfo->PictureNumber = (LONGLONG)pinContext->FrameNumber;
    }

    if (pinContext->Still) InterlockedExchange(&device->PhotoState,0);
    KsStreamPointerUnlock(streamPointer, TRUE);
    InterlockedIncrement(&device->FrameDeliveredCount);
    return STATUS_PENDING;
}

static VOID
AvDriverUnload(_In_ PDRIVER_OBJECT DriverObject)
{
    PDRIVER_UNLOAD ksUnload = g_AvKsUnload;

    if (g_AvWdfDriver != NULL) {
        WdfDriverMiniportUnload(g_AvWdfDriver);
        g_AvWdfDriver = NULL;
    }
    if (ksUnload != NULL) {
        ksUnload(DriverObject);
    }
}

NTSTATUS
DriverEntry(_In_ PDRIVER_OBJECT DriverObject,
            _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    OBJECT_ATTRIBUTES oa; HANDLE key; ULONG buf[8],got;
    UNICODE_STRING value=RTL_CONSTANT_STRING(L"LegacyFrontOnly");
    InitializeObjectAttributes(&oa,RegistryPath,OBJ_CASE_INSENSITIVE|OBJ_KERNEL_HANDLE,NULL,NULL);
    if (NT_SUCCESS(ZwOpenKey(&key,KEY_QUERY_VALUE,&oa))) {
        PKEY_VALUE_PARTIAL_INFORMATION v=(PVOID)buf;
        if (NT_SUCCESS(ZwQueryValueKey(key,&value,KeyValuePartialInformation,v,sizeof buf,&got)) &&
            v->Type==REG_DWORD && v->DataLength==4) g_LegacyFrontOnly=*(ULONG *)v->Data!=0;
        ZwClose(key);
    }
    g_AvWdfDriver = NULL;
    g_AvKsUnload = NULL;
    WDF_DRIVER_CONFIG_INIT(&config, WDF_NO_EVENT_CALLBACK);
    config.DriverInitFlags |= WdfDriverInitNoDispatchOverride;
    status = WdfDriverCreate(
        DriverObject,
        RegistryPath,
        WDF_NO_OBJECT_ATTRIBUTES,
        &config,
        &g_AvWdfDriver);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = KsInitializeDriver(
        DriverObject, RegistryPath, &AvDeviceDescriptor);
    if (!NT_SUCCESS(status)) {
        WdfDriverMiniportUnload(g_AvWdfDriver);
        g_AvWdfDriver = NULL;
        return status;
    }
    g_AvKsUnload = DriverObject->DriverUnload;
    DriverObject->DriverUnload = AvDriverUnload;
    return STATUS_SUCCESS;
}
