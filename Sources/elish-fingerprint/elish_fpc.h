/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "elish_qseecom.h"

#define ELISH_FPC_HAT_BYTES 69u
#define ELISH_FPC_MAX_FINGERS 25u
#define ELISH_FPC_MAX_DATABASE (8u*1024u*1024u)
typedef struct {
    ELISH_QSEECOM Transport;
    KMUTEX Lock;
    PUCHAR Packet;
    LONG LastStatus;
    ULONGLONG Challenge;
    BOOLEAN SensorReady,BiometricReady,AuthorizationBound,Authorized,Enrolling,Complete,NeedLift;
} ELISH_FPC;

NTSTATUS ElishFpcOpen(ELISH_FPC *Context, PCUNICODE_STRING FirmwareDirectory);
NTSTATUS ElishFpcClose(ELISH_FPC *Context);
NTSTATUS ElishFpcBindAuthorization(ELISH_FPC *Context,const UCHAR *Opaque,ULONG Bytes);
NTSTATUS ElishFpcPreEnroll(ELISH_FPC *Context, PULONGLONG Challenge);
NTSTATUS ElishFpcAuthorizeEnroll(ELISH_FPC *Context, const UCHAR Hat[ELISH_FPC_HAT_BYTES]);
/* Board power/reset must be ready before this call. */
NTSTATUS ElishFpcInitializeSensor(ELISH_FPC *Context);
NTSTATUS ElishFpcInitializeBiometric(ELISH_FPC *Context, ULONG Group);
NTSTATUS ElishFpcArm(ELISH_FPC *Context, BOOLEAN FingerDown);
NTSTATUS ElishFpcCheckIrq(ELISH_FPC *Context,BOOLEAN FingerDown,PBOOLEAN Ready);
NTSTATUS ElishFpcCapture(ELISH_FPC *Context, PULONG Detail);
NTSTATUS ElishFpcSleep(ELISH_FPC *Context);
NTSTATUS ElishFpcBeginEnroll(ELISH_FPC *Context);
NTSTATUS ElishFpcUpdateEnroll(ELISH_FPC *Context, PULONG Remaining);
NTSTATUS ElishFpcEndEnroll(ELISH_FPC *Context, PULONG Finger);
NTSTATUS ElishFpcIdentify(ELISH_FPC *Context, ULONGLONG Challenge, PULONG Finger);
NTSTATUS ElishFpcEnumerate(ELISH_FPC *Context, ULONG Fingers[ELISH_FPC_MAX_FINGERS], PULONG Count);
NTSTATUS ElishFpcRemove(ELISH_FPC *Context, ULONG Finger);
NTSTATUS ElishFpcImportDatabase(ELISH_FPC *Context, const UCHAR *Database, ULONG Bytes);
NTSTATUS ElishFpcExportDatabase(ELISH_FPC *Context, PUCHAR *Database, PULONG Bytes);
VOID ElishFpcFreeDatabase(PUCHAR Database, ULONG Bytes);
