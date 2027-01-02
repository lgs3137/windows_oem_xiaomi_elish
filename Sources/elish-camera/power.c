/* Elish sensor power. PM8008 changes go through the I2C15 owner's locked path. */
#include "elish_camera.h"
#include "elish_camera_power.h"
#include "../elish-soc/qcpep/QualcommPEP/api/elish_ov8856_power.h"

WDFDEVICE g_camera;
static WDFIOTARGET bus;
static WDFIOTARGET platform;
static BOOLEAN avdd, dvdd, vaf;
static BOOLEAN sensorCleanupFailed;
static const ULONG frontPins[] = { 76, 97, 107, 108, 109 };
static const ULONG rearPins[] = { 76, 94, 101, 102, 93 };
C_ASSERT(RTL_NUMBER_OF(frontPins)==RTL_NUMBER_OF(rearPins));
static const ULONG depthPins[] = { 76, 95, 103, 104, 26 };
C_ASSERT(RTL_NUMBER_OF(depthPins)==RTL_NUMBER_OF(frontPins));
#define pins (CameraDepth ? depthPins : CameraRear ? rearPins : frontPins)
#define DVDD (CameraRear ? CAM_REAR_DVDD : CAM_FRONT_DVDD)
#define AVDD (CameraDepth ? CAM_DEPTH_AVDD : CameraRear ? CAM_REAR_AVDD : CAM_FRONT_AVDD)
static ULONG ctl[RTL_NUMBER_OF(frontPins)], io[RTL_NUMBER_OF(frontPins)];
static BOOLEAN saved;

static NTSTATUS OpenTarget(WDFIOTARGET *target, PCWSTR path)
{
    UNICODE_STRING name;
    WDF_IO_TARGET_OPEN_PARAMS params;
    NTSTATUS st = WdfIoTargetCreate(g_camera, WDF_NO_OBJECT_ATTRIBUTES, target);
    if (!NT_SUCCESS(st)) return st;
    RtlInitUnicodeString(&name, path);
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&params, &name, GENERIC_READ);
    params.ShareAccess = FILE_SHARE_READ | FILE_SHARE_WRITE;
    st = WdfIoTargetOpen(*target, &params);
    if (!NT_SUCCESS(st)) { WdfObjectDelete(*target); *target = NULL; }
    return st;
}

static NTSTATUS SendPlatformPower(ULONG code, ELISH_OV8856_POWER_RESULT *result)
{
    WDF_MEMORY_DESCRIPTOR output;
    ULONG_PTR bytes = 0;
    NTSTATUS st;
    RtlZeroMemory(result, sizeof(*result));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output, result, sizeof(*result));
    st = WdfIoTargetSendInternalIoctlSynchronously(platform, NULL, code,
                                                  NULL, &output, NULL, &bytes);
    if (NT_SUCCESS(st) && (bytes != sizeof(*result) || result->version != 1))
        st = STATUS_REVISION_MISMATCH;
    LogLine("%s PEP %s: transport=%08X stage=%lu status=%08X cleanup=%08X S4A=%lu BOB=%lu S8C=%lu L1C=%lu MCLK=%lu",
            SENSOR_NAME, code != ELISH_OV8856_RELEASE ? "acquire" : "release", st, result->stage,
            result->status, result->cleanup, result->s4a_mv, result->bob_mv,
            result->s8c_mv, result->l1c_mv, result->mclk_hz);
    return NT_SUCCESS(st) ? result->status : st;
}

NTSTATUS CameraPlatformPower(BOOLEAN acquire)
{
    ELISH_OV8856_POWER_RESULT result;
    NTSTATUS st;
    if (!acquire && !platform) return STATUS_INVALID_DEVICE_STATE;
    if (acquire) {
        if (platform || sensorCleanupFailed) return STATUS_INVALID_DEVICE_STATE;
        st = OpenTarget(&platform, ELISH_OV8856_POWER_ENDPOINT);
        if (!NT_SUCCESS(st)) {
            LogLine("camera PEP open=%08X", st);
            return st;
        }
        st = SendPlatformPower(CameraDepth ? ELISH_HI556_ACQUIRE : CameraRear ? ELISH_OV13B10_ACQUIRE : ELISH_OV8856_ACQUIRE, &result);
        if (NT_SUCCESS(st)) {
            if (result.stage == ELISH_OV8856_READY && result.mclk_hz == 19200000u)
                return STATUS_SUCCESS;
            (VOID)SendPlatformPower(ELISH_OV8856_RELEASE, &result);
            st = STATUS_DEVICE_CONFIGURATION_ERROR;
        }
    } else {
        st = SendPlatformPower(ELISH_OV8856_RELEASE, &result);
    }
    WdfObjectDelete(platform);
    platform = NULL;
    return st;
}

static NTSTATUS Send(WDFIOTARGET target, ULONG code, ELISH_CAM_LDO_REQUEST *r)
{
    KEVENT event;
    IO_STATUS_BLOCK ios;
    PDEVICE_OBJECT dev = WdfIoTargetWdmGetTargetDeviceObject(target);
    PIRP irp;
    NTSTATUS st;
    KeInitializeEvent(&event, NotificationEvent, FALSE);
    irp = IoBuildDeviceIoControlRequest(code, dev, r, r ? sizeof(*r) : 0,
             r, r ? sizeof(*r) : 0, TRUE, &event, &ios);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;
    IoGetNextIrpStackLocation(irp)->FileObject = WdfIoTargetWdmGetTargetFileObject(target);
    LogLine("internal %08X stack %lu", code, IoGetRemainingStackSize());
    st = IoCallDriver(dev, irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        st = ios.Status;
    }
    if (NT_SUCCESS(st) && r && ios.Information != sizeof(*r)) st = STATUS_DATA_ERROR;
    return st;
}

static NTSTATUS SetLdo(USHORT base, BOOLEAN on, BOOLEAN *active)
{
    ELISH_CAM_LDO_REQUEST r = { base, 0, on, 0 };
    NTSTATUS st = Send(bus, ELISH_CAM_LDO, &r);
    if (NT_SUCCESS(st)) {
        *active = on;
        MsSleep(4);
        r.Enable = 2; /* read-back only */
        st = Send(bus, ELISH_CAM_LDO, &r);
        if (NT_SUCCESS(st) && ((!!(r.Ready & 0x80) != !!on) ||
            (on && r.Millivolts != ElishCameraMillivolts(base))))
            st = STATUS_DEVICE_POWER_FAILURE;
    }
    LogLine("pm8008: %04X en=%u mv=%u status=%02X st=%08X", base, on, r.Millivolts, r.Ready, st);
    return st;
}

NTSTATUS CameraLensPower(VOID)
{
    if (!CameraRear || !bus || !avdd || !dvdd || vaf) return STATUS_INVALID_DEVICE_STATE;
    return SetLdo(CAM_REAR_AF, TRUE, &vaf);
}

NTSTATUS CameraPowerOff(VOID)
{
    ULONG i;
    NTSTATUS d = STATUS_SUCCESS, a = STATUS_SUCCESS;
    NTSTATUS f = vaf ? SetLdo(CAM_REAR_AF, FALSE, &vaf) : STATUS_SUCCESS;
    if (saved) TlmmSetGpioOut(pins[4], 0, 0, 0);
    if (dvdd) d = SetLdo(DVDD, FALSE, &dvdd);
    if (avdd) a = SetLdo(AVDD, FALSE, &avdd);
    if (saved) for (i = RTL_NUMBER_OF(frontPins); i > 0; --i)
        TlmmRestore(pins[i-1], ctl[i-1], io[i-1] & 2);
    saved = avdd = dvdd = vaf = FALSE;
    if (bus) { WdfObjectDelete(bus); bus = NULL; }
    if (!NT_SUCCESS(f) || !NT_SUCCESS(d) || !NT_SUCCESS(a)) {
        LogLine("camera PM8008 rollback: DVDD=%08X AVDD=%08X", d, a);
        sensorCleanupFailed = TRUE;
    }
    return !NT_SUCCESS(f) ? f : NT_SUCCESS(d) ? a : d;
}

NTSTATUS CameraPowerOn(PUCHAR cci)
{
    ULONG i, irq = 0, chip = 0;
    UCHAR b;
    NTSTATUS st = OpenTarget(&bus, ELISH_CAM_BUS_NAME);
    LogLine("i2c15 open=%08X", st);
    if (!NT_SUCCESS(st)) return st;
    for (i = 0; i < RTL_NUMBER_OF(frontPins); ++i)
        if (!TlmmSave(pins[i], &ctl[i], &io[i])) return STATUS_INSUFFICIENT_RESOURCES;
    saved = TRUE;
    TlmmSetGpioOut(pins[4], 0, 0, 0);
    TlmmSetFunc(pins[1], 1, 0, (CameraDepth || CameraRear) ? 1 : 0);
    TlmmSetFunc(pins[2], 1, 3, 0);
    TlmmSetFunc(pins[3], 1, 3, 0);
    TlmmSetGpioOut(pins[0], 1, 3, 0);
    MsSleep(3);
    {
        ELISH_CAM_LDO_REQUEST probe = {CameraDepth ? AVDD : DVDD, 0, 2, 0};
        st = Send(bus, ELISH_CAM_LDO, &probe);
        LogLine("PM8008 read st=%08X mv=%u", st, probe.Millivolts);
        if (!NT_SUCCESS(st)) return st;
    }
    MsSleep(2);
    st = SetLdo(AVDD, TRUE, &avdd);
    if (!NT_SUCCESS(st)) return st;
    if (!CameraDepth) st = SetLdo(DVDD, TRUE, &dvdd);
    if (!NT_SUCCESS(st)) return st;
    TlmmSetGpioOut(pins[4], 1, 0, 0);
    MsSleep(CameraDepth ? 20 : 5);
    if (!CciResetAndInit(cci, SENSOR_MASTER, TRUE) && !CciResetAndInit(cci, SENSOR_MASTER, FALSE)) return STATUS_IO_TIMEOUT;
    for (i = 0; i < (CameraDepth ? 2u : 3u); i++) {
        st = CciReadReg16(cci, SENSOR_MASTER, SENSOR_ADDR, (USHORT)((CameraDepth ? 0x0f16 : 0x300a)+i), &b, &irq);
        if (!NT_SUCCESS(st)) { LogLine("%s read st=%08X irq=%08X", SENSOR_NAME, st, irq); return st; }
        chip = (chip << 8) | b;
    }
    LogLine("%s chip=%06X", SENSOR_NAME, chip);
    return chip == (CameraDepth ? 0x0556u : CameraRear ? 0x560d42u : 0x00885au) ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}
