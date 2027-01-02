/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "elish_qsee.h"

#define ELISH_QSEECOM_MAX_BUFFER (16u*1024u*1024u)
#define ELISH_QSEECOM_IMAGE_ALIGN (4u*1024u*1024u)

typedef struct {
    PVOID Allocation,Address;
    PMDL Mdl;
    SIZE_T AllocationBytes,Bytes;
    ULONGLONG Physical,Bridge;
    BOOLEAN Registered,RegistrationUnknown;
} ELISH_QSEE_BUFFER;

typedef struct {
    ELISH_QSEE Provider;
    KMUTEX Lock;
    ELISH_QSEE_BUFFER Message,Payload,Image,Whitelist;
    ULONGLONG LastResult[3];
    ULONG Application;
    BOOLEAN Owned,Opened,Poisoned;
} ELISH_QSEECOM;

/* One context owns one TA. Calls are PASSIVE_LEVEL, internally serialized.
 * No request or physical address from user mode is accepted here. */
NTSTATUS ElishQseeComOpen(ELISH_QSEECOM *Context);
NTSTATUS ElishQseeComClose(ELISH_QSEECOM *Context);
NTSTATUS ElishQseeComLookup(ELISH_QSEECOM *Context, const CHAR *Name, PULONG Application);
NTSTATUS ElishQseeComLoad(ELISH_QSEECOM *Context, const CHAR *Name, PCUNICODE_STRING FirmwareDirectory);
NTSTATUS ElishQseeComSend(ELISH_QSEECOM *Context, PVOID Request, ULONG RequestBytes,
                        PVOID Response, ULONG ResponseBytes, PVOID Payload, ULONG PayloadBytes,
                        ULONG PatchOffset, ULONG PatchWidth);
/* Native keymasterdeviceutils client: 0xa000-byte arena, DWORD response alignment. */
#define ELISH_KEYMASTER_ARENA_BYTES 0xa000u
NTSTATUS ElishQseeComSendKeymaster(ELISH_QSEECOM *Context,PVOID Request,ULONG RequestBytes,
                                  PVOID Response,ULONG ResponseCapacity);
/* Same native whitelist channel, with a bounded fixed-size legacy reply. */
NTSTATUS ElishQseeComSendKeymasterReply(ELISH_QSEECOM *Context,PVOID Request,ULONG RequestBytes,
                                       PVOID Response,ULONG ResponseBytes);
