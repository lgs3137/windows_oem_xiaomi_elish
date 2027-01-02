#pragma once
#include <ntddk.h>
#include <wdf.h>

#include <ntstrsafe.h>

/* Logging */
VOID LogLine(PCSTR fmt, ...);

/* MMIO & Sleep */
PUCHAR MapPhys(ULONGLONG pa, SIZE_T len);
VOID   UnmapPhys(PUCHAR p, SIZE_T len);
ULONG  R32(PUCHAR base, ULONG off);
VOID   W32(PUCHAR base, ULONG off, ULONG val);
VOID   MsSleep(ULONG ms);

/* Polling & Clock Helpers */
BOOLEAN PollZeroMask(PUCHAR base, ULONG off, ULONG mask, ULONG maxUs, ULONG *lastVal);
BOOLEAN PollSetMask(PUCHAR base, ULONG off, ULONG mask, ULONG maxUs, ULONG *lastVal);
BOOLEAN EnableBranch(PUCHAR base, PCSTR name, ULONG off, ULONG timeoutUs);

/* TLMM & PEP */
BOOLEAN  TlmmSave(ULONG pin, ULONG *ctl, ULONG *io);
VOID     TlmmRestore(ULONG pin, ULONG ctl, ULONG io);
VOID     TlmmSetFunc(ULONG pin, ULONG func, ULONG pull, ULONG drv);
VOID     TlmmSetGpioOut(ULONG pin, ULONG val, ULONG pull, ULONG drv);

/* Common Stage 1 clock/CCI bring-up & CCI read/write */
#define GCC_CAM_PA     0x0010B000ull
#define GCC_CAM_SZ     0x1000
#define CAMCC_PA       0x0AD00000ull
#define CAMCC_SZ       0x10000
/* Selected only while holding previewLock. One exclusive hardware session. */
extern BOOLEAN CameraRear, CameraDepth, CameraDepthBinned;
#define SENSOR_ADDR (CameraDepth ? 0x20u : 0x10u)
NTSTATUS Hi556Write(PUCHAR cci, USHORT reg, USHORT value);
#define SENSOR_NAME (CameraDepth ? "Hi556" : CameraRear ? "OV13B10" : "OV8856")
#define SENSOR_MASTER (CameraRear ? 0u : 1u)
#define SENSOR_CCI_PA ((CameraRear || CameraDepth) ? 0x0AC4F000ull : CCI1_PA)
#define CAM_W (CameraDepthBinned ? ELISHCAM_DEPTH_BIN_WIDTH : CameraDepth ? ELISHCAM_DEPTH_WIDTH : CameraRear ? ELISHCAM_REAR_WIDTH : ELISHCAM_WIDTH)
#define CAM_H (CameraDepthBinned ? ELISHCAM_DEPTH_BIN_HEIGHT : CameraDepth ? ELISHCAM_DEPTH_HEIGHT : CameraRear ? ELISHCAM_REAR_HEIGHT : ELISHCAM_HEIGHT)
#define CAM_BPL (CameraDepthBinned ? ELISHCAM_DEPTH_BIN_STRIDE : CameraDepth ? ELISHCAM_DEPTH_STRIDE : CameraRear ? ELISHCAM_REAR_STRIDE : ELISHCAM_STRIDE)
#define CAM_FRAME_BYTES (CAM_H * CAM_BPL)
#define CCI1_PA        0x0AC50000ull
#define CCI1_SZ        0x1000

BOOLEAN  CciResetAndInit(PUCHAR cci, ULONG master, BOOLEAN fastMode);
NTSTATUS CciReadReg16(PUCHAR cci, ULONG master, UCHAR addr7, USHORT reg16, UCHAR *valOut, ULONG *irqLog);
NTSTATUS CciWriteReg8(PUCHAR cci, ULONG master, UCHAR addr7, USHORT reg16, UCHAR val8, ULONG *irqLog);
NTSTATUS CameraProbe(PUCHAR cci, ULONG code, PVOID output, BOOLEAN *keepPower);
NTSTATUS CameraCheckPhyRails(VOID);

#include "elish_camera_ioctl.h"
NTSTATUS CameraPowerOn(PUCHAR cci);
NTSTATUS CameraLensPower(VOID);
NTSTATUS CameraLensCommand(PUCHAR cci, USHORT word);
NTSTATUS CameraPowerOff(VOID);
NTSTATUS CameraPlatformPower(BOOLEAN acquire);
extern WDFDEVICE g_camera;
NTSTATUS CameraCheckDovdd(VOID);

/* One VCM reservation. Only a completed, reset write master may release it. */
typedef struct CAM_FRAME_MAP CAM_FRAME_MAP;
NTSTATUS FrameOpen(CAM_FRAME_MAP **map, BOOLEAN requireRoute, BOOLEAN ife1);
NTSTATUS FrameClose(CAM_FRAME_MAP *map, BOOLEAN idle);
PUCHAR FrameBytes(CAM_FRAME_MAP *map);
ULONG FrameIova(CAM_FRAME_MAP *map);
BOOLEAN FrameHealthy(CAM_FRAME_MAP *map);
NTSTATUS FrameInspect(VOID);
BOOLEAN FrameGuardIntact(CAM_FRAME_MAP *map);
BOOLEAN FrameHasPixels(const VOID *data);
BOOLEAN FramePrepare(CAM_FRAME_MAP *map);
NTSTATUS CameraPreview(ELISHCAM_FRAME_HDR *output,BOOLEAN *keepPower,ULONG focus);
NTSTATUS CameraEndPreview(BOOLEAN keepPower);
