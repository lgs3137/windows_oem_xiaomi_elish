#pragma once

/* Kernel-internal, Elish only. No caller-supplied addresses or voltages. */
#define ELISH_OV8856_POWER_ENDPOINT L"\\Device\\ElishOv8856PepV1"
#define ELISH_OV8856_ACQUIRE CTL_CODE(0x8C05, 0x900, METHOD_BUFFERED, FILE_ANY_ACCESS)
/* Same exclusive platform lease. Only the sensor clock pair differs. */
#define ELISH_OV13B10_ACQUIRE CTL_CODE(0x8C05, 0x902, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define ELISH_HI556_ACQUIRE CTL_CODE(0x8C05, 0x903, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define ELISH_OV8856_RELEASE CTL_CODE(0x8C05, 0x901, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _ELISH_OV8856_POWER_RESULT {
    ULONG version;
    ULONG stage;
    NTSTATUS status;
    NTSTATUS cleanup;
    ULONG s4a_mv;
    ULONG s8c_mv;
    ULONG l1c_mv;
    ULONG bob_mv;
    ULONG mclk_hz;
} ELISH_OV8856_POWER_RESULT;

enum {
    ELISH_OV8856_PROVIDER = 1,
    ELISH_OV8856_S4A,
    ELISH_OV8856_BOB,
    ELISH_OV8856_S8C,
    ELISH_OV8856_L1C,
    ELISH_OV8856_MMCX,
    ELISH_OV8856_CAMCC,
    ELISH_OV8856_READY,
    ELISH_HI556_L2C
};
