/* Kernel-only PEP -> QCDX cached temperature contract; no MMIO in consumers. */
#pragma once
#define ELISH_THERMAL_CALLBACK L"\\Callback\\ElishThermal"
#define ELISH_THERMAL_VERSION 1u
#define ELISH_THERMAL_MAX_AGE (2ull * 10000000ull)
typedef struct _ELISH_THERMAL_SAMPLE {
    ULONG Size, Version, ValidMask;
    LONG CpuDeciC;
    LONG SensorDeciC[16]; /* TSENS0 TM 0x0c263000, hardware sensor IDs */
    ULONGLONG Tick100ns;
} ELISH_THERMAL_SAMPLE;
