/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once

typedef struct {
    WDFQUEUE Events;
    PVOID Pin;
    BOOLEAN Registered;
    BOOLEAN Armed;
    BOOLEAN Candidate;
    ULONGLONG Since;
    ULONGLONG Next;
    ULONG Pending;
    volatile LONG Open;
    volatile LONG InD0;
    volatile LONG CapsReads;
    volatile LONG EventReads;
} ELISH_LID;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(ELISH_LID, ElishLid)

NTSTATUS elish_lid_create(WDFDEVICE device);
void elish_lid_prepare(WDFDEVICE device);
void elish_lid_release(WDFDEVICE device);
void elish_lid_tick(ELISH_LID *lid);
EVT_WDF_DEVICE_D0_ENTRY ElishLidD0Entry;
EVT_WDF_DEVICE_D0_EXIT ElishLidD0Exit;
