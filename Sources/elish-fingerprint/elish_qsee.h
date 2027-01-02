/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <ntddk.h>

/* QcTrEE Core PassThrough v1 request. Not a user-mode raw-SMC API. */
typedef struct {
    ULONG Command;
    ULONG ArgumentInfo;
    ULONGLONG Arguments[10];
} ELISH_QSEE_CALL;
typedef struct {
    LONGLONG Status;
    ULONGLONG Results[3];
} ELISH_QSEE_RESULT;
typedef struct {
    PFILE_OBJECT File;
    PDEVICE_OBJECT Device;
    ULONG InterfaceVersion;
    ULONG MajorVersion;
    ULONG MinorVersion;
} ELISH_QSEE;

C_ASSERT(sizeof(ELISH_QSEE_CALL)==88);
C_ASSERT(sizeof(ELISH_QSEE_RESULT)==32);
NTSTATUS ElishQseeOpen(ELISH_QSEE *Context);
VOID ElishQseeClose(ELISH_QSEE *Context);
NTSTATUS ElishQseeGetVersion(ELISH_QSEE *Context, ELISH_QSEE_RESULT *Result);
NTSTATUS ElishQseeIsAvailable(ELISH_QSEE *Context, ULONG Function, ELISH_QSEE_RESULT *Result);
/* Kernel-only backend entry; never forward values supplied by a user IOCTL. */
NTSTATUS ElishQseeKernelCall(ELISH_QSEE *Context, ELISH_QSEE_CALL *Call, ELISH_QSEE_RESULT *Result);
/* QSEECOM path: the provider owns serialization, busy retries and existing
 * RPMB/SFS listener dispatch. Output is three QSEE results, without the raw
 * SCM status slot used by FunctionCode 0. */
NTSTATUS ElishQseeApplicationCall(ELISH_QSEE *Context, ELISH_QSEE_CALL *Call, ULONGLONG Results[3]);
