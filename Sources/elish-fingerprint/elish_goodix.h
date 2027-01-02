/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "elish_qseecom.h"
#include "goodix-qsee-proto.h"

#define ELISH_GOODIX_INFORMATION_BYTES 5500u
#define ELISH_GOODIX_AUTHORIZATION_BYTES 256u
/* The initial progress notification may still report all 26 samples. */
#define ELISH_GOODIX_MAX_SAMPLES 26u
typedef struct {
    ELISH_QSEECOM Transport;
    KMUTEX Lock;
    PUCHAR IrqPayload;
    ULONG Token,Group,LastStatus,PendingFinger;
    ULONGLONG Challenge;
    BOOLEAN AuthorizationBound,Initialized,Enrolling,Authenticating;
    /* An IRQ can leave several messages queued after the GPIO deasserts.
     * Retain this across separate WBF sample requests until mask zero. */
    BOOLEAN QueuePending;
} ELISH_GOODIX;

NTSTATUS ElishGoodixOpen(ELISH_GOODIX *Context, PCUNICODE_STRING FirmwareDirectory);
NTSTATUS ElishGoodixClose(ELISH_GOODIX *Context);
/* Opaque, unmodified response from this boot's native Keymaster provider.
 * Kernel-only handoff; never persist or log the response bytes. */
NTSTATUS ElishGoodixBindAuthorization(ELISH_GOODIX *Context,const UCHAR Authorization[ELISH_GOODIX_AUTHORIZATION_BYTES]);
NTSTATUS ElishGoodixQueryInformation(ELISH_GOODIX *Context, UCHAR Information[ELISH_GOODIX_INFORMATION_BYTES]);
/* Call only after the board controller has powered and reset the sensor. */
NTSTATUS ElishGoodixInitialize(ELISH_GOODIX *Context, UCHAR Information[ELISH_GOODIX_INFORMATION_BYTES]);
NTSTATUS ElishGoodixSetGroup(ELISH_GOODIX *Context, ULONG Group);
NTSTATUS ElishGoodixPreEnroll(ELISH_GOODIX *Context, PULONGLONG Challenge);
/* Signed HAT comes from the real credential verification path. No token minting. */
NTSTATUS ElishGoodixBeginEnroll(ELISH_GOODIX *Context, const UCHAR Hat[GOODIX_QSEE_HAT_SIZE]);
NTSTATUS ElishGoodixAuthenticate(ELISH_GOODIX *Context);
NTSTATUS ElishGoodixHandleIrq(ELISH_GOODIX *Context, struct goodix_qsee_irq_result *Event, PBOOLEAN Matched);
NTSTATUS ElishGoodixSave(ELISH_GOODIX *Context, PULONG Finger);
NTSTATUS ElishGoodixCancel(ELISH_GOODIX *Context);
NTSTATUS ElishGoodixEnumerate(ELISH_GOODIX *Context, struct goodix_qsee_finger Fingers[GOODIX_QSEE_ENUMERATE_MAX], PULONG Count);
NTSTATUS ElishGoodixRemove(ELISH_GOODIX *Context, ULONG Finger);
