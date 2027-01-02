/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <ntddk.h>
#include "../elish-soc/qcpep/QualcommPEP/api/elish_fingerprint_power.h"
typedef struct {
    PDEVICE_OBJECT Device;
    PFILE_OBJECT File;
    ELISH_FP_BOARD_RESULT State;
    BOOLEAN Acquired;
} ELISH_FP_BOARD;
NTSTATUS ElishBoardOpen(ELISH_FP_BOARD* Board,ULONG Vendor);
NTSTATUS ElishBoardCall(ELISH_FP_BOARD* Board,ULONG Operation);
NTSTATUS ElishBoardClose(ELISH_FP_BOARD* Board);
