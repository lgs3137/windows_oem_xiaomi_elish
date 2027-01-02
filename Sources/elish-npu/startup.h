#pragma once
#include "../elish-soc/start_guard.h"
/* Keep boot state separate from the INF's PnP configuration. States 1 and 2
 * are armed once and armed persistently. State 0 means interrupted/disarmed. */
#define NPU_TOKEN L"\\SystemRoot\\System32\\drivers\\elish-npu\\startup.state"
static const UNICODE_STRING InstallSession = RTL_CONSTANT_STRING(
    L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\ElishNpuInstallSession");
static NTSTATUS ArmPersistent(VOID)
{
    return ElishChangeDwordFile(NPU_TOKEN, 0, 2, NULL);
}
