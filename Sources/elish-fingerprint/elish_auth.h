/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "elish_goodix.h"
#include "elish_fpc.h"
#include "elish_fingerprint.h"
/* Call once for this driver lifetime, before loading a fingerprint TA.
 * Serialised by the device lock; it must not run in a PnP/power callback. */
NTSTATUS ElishAuthInitialize(VOID);
NTSTATUS ElishAuthBindGoodix(ELISH_GOODIX* Sensor);
NTSTATUS ElishAuthBindFpc(ELISH_FPC* Sensor);
NTSTATUS ElishAuthEnroll(ULONG Vendor,PVOID Sensor,ELISH_AUTH_CREDENTIAL* Credential);
NTSTATUS ElishAuthPrepare(ELISH_AUTH_CREDENTIAL* Credential);
