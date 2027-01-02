#pragma once
/* Kernel-only board-resource lease. No addresses, voltages or SCM commands
 * are accepted from callers. GPIO23/125 are exclusive between both vendors. */
#define ELISH_FP_POWER_ENDPOINT L"\\Device\\ElishFingerprintPepV1"
#define ELISH_FP_BOARD_GOODIX CTL_CODE(0x8C15,0x900,METHOD_BUFFERED,FILE_ANY_ACCESS)
#define ELISH_FP_BOARD_FPC CTL_CODE(0x8C15,0x901,METHOD_BUFFERED,FILE_ANY_ACCESS)
#define ELISH_FP_BOARD_RELEASE CTL_CODE(0x8C15,0x902,METHOD_BUFFERED,FILE_ANY_ACCESS)
#define ELISH_FP_BOARD_RESET CTL_CODE(0x8C15,0x903,METHOD_BUFFERED,FILE_ANY_ACCESS)
#define ELISH_FP_BOARD_STATE CTL_CODE(0x8C15,0x904,METHOD_BUFFERED,FILE_ANY_ACCESS)
/* Active lease GPIO sample; no PMIC observer transaction in the IRQ poll loop. */
#define ELISH_FP_BOARD_IRQ CTL_CODE(0x8C15,0x905,METHOD_BUFFERED,FILE_ANY_ACCESS)
typedef struct {
    ULONG Version,Vendor,Stage;
    NTSTATUS Status,Cleanup;
    ULONG Microvolts,Enabled,Irq,Reset;
} ELISH_FP_BOARD_RESULT;
