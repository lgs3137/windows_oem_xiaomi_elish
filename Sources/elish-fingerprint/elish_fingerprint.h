/* SPDX-License-Identifier: Apache-2.0 */
/*
 * elish-fingerprint.h - Shared WBDI + Vendor IOCTL + WinBio ABI definitions
 * for Xiaomi Pad 5 Pro (elish, SM8250).
 *
 * Compatible with both kernel-mode WDM (WDK) and user-mode Win32.
 */
#ifndef ELISH_FINGERPRINT_H
#define ELISH_FINGERPRINT_H

#if defined(_KERNEL_MODE)
#include <ntddk.h>
typedef unsigned char uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int uint32_t;
typedef long int32_t;
typedef __int64 int64_t;
#else
#include <stdint.h>
#endif
#include <stddef.h>

#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((uint32_t)(DeviceType) << 16) | ((uint32_t)(Access) << 14) | ((uint32_t)(Function) << 2) | (uint32_t)(Method))
#endif

#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED 0u
#endif
#ifndef FILE_ANY_ACCESS
#define FILE_ANY_ACCESS 0u
#endif
#ifndef FILE_DEVICE_BIOMETRIC
#define FILE_DEVICE_BIOMETRIC 0x00000044u
#endif

/* Standard WBDI IOCTLs (winbio_ioctl.h) */
#define IOCTL_BIOMETRIC_GET_ATTRIBUTES    CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x001u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_RESET             CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x002u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_CALIBRATE         CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x003u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_GET_SENSOR_STATUS CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x004u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_CAPTURE_DATA      CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x005u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_UPDATE_FIRMWARE   CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x006u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_GET_SUPPORTED_ALGORITHMS CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x007u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Vendor IOCTLs between elish-fingerprint-engine.dll and elish-fingerprint.sys. */
#define IOCTL_ELISH_FP_GET_SENSOR_INFO         CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x800u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ELISH_FP_BEGIN_ENROLL            CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x801u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ELISH_FP_UPDATE_ENROLL           CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x802u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ELISH_FP_COMMIT_ENROLL           CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x803u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ELISH_FP_DISCARD_ENROLL          CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x804u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ELISH_FP_IDENTIFY                CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x805u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_ELISH_FP_VALIDATE_CAPTURE        CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x806u, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_ELISH_FP_AUTHORIZE_ENROLL CTL_CODE(FILE_DEVICE_BIOMETRIC,0x807u,METHOD_BUFFERED,FILE_ANY_ACCESS)
#define IOCTL_ELISH_FP_PREPARE_CREDENTIAL CTL_CODE(FILE_DEVICE_BIOMETRIC,0x80au,METHOD_BUFFERED,FILE_ANY_ACCESS)
#define ELISH_AUTH_SECRET_BYTES 32u
#define ELISH_AUTH_HANDLE_BYTES 256u
typedef struct {
    uint32_t PayloadSize,UserId,HandleBytes;
    uint8_t Secret[ELISH_AUTH_SECRET_BYTES],Handle[ELISH_AUTH_HANDLE_BYTES];
} ELISH_AUTH_CREDENTIAL;

/* GUID_DEVINTERFACE_BIOMETRIC_READER = {E2B5183A-99EA-4CC3-AD6B-80CA8D715B80} */
typedef struct _ELISH_GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
} ELISH_GUID;

static const ELISH_GUID kGuidDevInterfaceBiometricReader = {
    0xE2B5183Au, 0x99EAu, 0x4CC3u, { 0xAD, 0x6B, 0x80, 0xCA, 0x8D, 0x71, 0x5B, 0x80 }
};

/* ElishFpCaptureFormat = {E1158250-0101-4F50-9784-0D2E97D8736B} */
static const ELISH_GUID kElishFpCaptureFormat = {
    0xE1158250u, 0x0101u, 0x4F50u, { 0x97, 0x84, 0x0D, 0x2E, 0x97, 0xD8, 0x73, 0x6B }
};

/* Standard WINBIO constants */
#define WINBIO_TYPE_FINGERPRINT            0x00000008u
#define WINBIO_SENSOR_BASIC_MODE           0x00000001u
#define WINBIO_SUBTYPE_NO_INFORMATION      0x00u
#define WINBIO_SUBTYPE_ANY                 0xFFu

#define WINBIO_CAPABILITY_SENSOR           0x00000001u
#define WINBIO_CAPABILITY_MATCHING         0x00000002u
#define WINBIO_CAPABILITY_DATABASE         0x00000004u
#define WINBIO_CAPABILITY_PROCESSING       0x00000008u

#define WINBIO_SENSOR_ACCEPT               1u
#define WINBIO_SENSOR_REJECT               2u
#define WINBIO_SENSOR_READY                3u
#define WINBIO_SENSOR_BUSY                 4u
#define WINBIO_SENSOR_NOT_CALIBRATED       5u
#define WINBIO_SENSOR_FAILURE              6u

#define WINBIO_NO_PURPOSE_AVAILABLE        0x00u
#define WINBIO_PURPOSE_VERIFY              0x01u
#define WINBIO_PURPOSE_IDENTIFY            0x02u
#define WINBIO_PURPOSE_ENROLL              0x04u
#define WINBIO_PURPOSE_ENROLL_FOR_VERIFICATION 0x08u
#define WINBIO_PURPOSE_ENROLL_FOR_IDENTIFICATION 0x10u

#define WINBIO_DATA_FLAG_RAW               0x20u
#define WINBIO_DATA_FLAG_PROCESSED         0x80u
#define WINBIO_DATA_FLAG_OPTION_MASK_PRESENT 0x08u

#define WINBIO_FP_TOO_HIGH                 1u
#define WINBIO_FP_TOO_LOW                  2u
#define WINBIO_FP_TOO_LEFT                 3u
#define WINBIO_FP_TOO_RIGHT                4u
#define WINBIO_FP_TOO_FAST                 5u
#define WINBIO_FP_TOO_SLOW                 6u
#define WINBIO_FP_POOR_QUALITY             7u
#define WINBIO_FP_TOO_SKEWED               8u
#define WINBIO_FP_TOO_SHORT                9u
#define WINBIO_FP_MERGE_FAILURE            10u

/* Standard WINBIO HRESULTs */
#define ELISH_S_OK                            ((int32_t)0x00000000L)
#define ELISH_E_INVALIDARG                    ((int32_t)0x80070057L)
#define ELISH_E_OUTOFMEMORY                   ((int32_t)0x8007000EL)
#define ELISH_E_NOTIMPL                       ((int32_t)0x80004001L)
#define ELISH_WINBIO_I_MORE_DATA              ((int32_t)0x00090001L)
#define ELISH_WINBIO_E_UNSUPPORTED_FACTOR     ((int32_t)0x80098001L)
#define ELISH_WINBIO_E_INVALID_UNIT           ((int32_t)0x80098002L)
#define ELISH_WINBIO_E_UNKNOWN_ID             ((int32_t)0x80098003L)
#define ELISH_WINBIO_E_CANCELED               ((int32_t)0x80098004L)
#define ELISH_WINBIO_E_NO_MATCH               ((int32_t)0x80098005L)
#define ELISH_WINBIO_E_CAPTURE_ABORTED        ((int32_t)0x80098006L)
#define ELISH_WINBIO_E_ENROLLMENT_IN_PROGRESS ((int32_t)0x80098007L)
#define ELISH_WINBIO_E_BAD_CAPTURE            ((int32_t)0x80098008L)
#define ELISH_WINBIO_E_INVALID_CONTROL_CODE   ((int32_t)0x80098009L)
#define ELISH_WINBIO_E_DATA_COLLECTION_IN_PROGRESS ((int32_t)0x8009800BL)
#define ELISH_WINBIO_E_UNSUPPORTED_DATA_FORMAT ((int32_t)0x8009800CL)
#define ELISH_WINBIO_E_UNSUPPORTED_DATA_TYPE  ((int32_t)0x8009800DL)
#define ELISH_WINBIO_E_UNSUPPORTED_PURPOSE    ((int32_t)0x8009800EL)
#define ELISH_WINBIO_E_INVALID_DEVICE_STATE   ((int32_t)0x8009800FL)
#define ELISH_WINBIO_E_DEVICE_BUSY            ((int32_t)0x80098010L)
#define ELISH_WINBIO_E_DATABASE_CANT_CREATE   ((int32_t)0x80098011L)
#define ELISH_WINBIO_E_DATABASE_NO_SUCH_RECORD ((int32_t)0x8009801BL)
#define ELISH_WINBIO_E_DATABASE_NO_RESULTS    ((int32_t)0x8009801FL)
#define ELISH_WINBIO_E_DATABASE_NO_MORE_RECORDS ((int32_t)0x80098020L)
#define ELISH_WINBIO_E_DUPLICATE_ENROLLMENT   ((int32_t)0x8009801CL)
#define ELISH_WINBIO_E_DEVICE_FAILURE         ((int32_t)0x80098036L)

#define WINBIO_MAX_STRING_LEN              256u
#define WINBIO_BIR_FIELD_BIOMETRIC_TYPE        0x0040u
#define WINBIO_BIR_FIELD_BIOMETRIC_SUBTYPE     0x0080u
#define WINBIO_BIR_FIELD_CBEFF_HEADER_VERSION  0x0100u
#define WINBIO_BIR_FIELD_PATRON_HEADER_VERSION 0x0200u
#define WINBIO_BIR_FIELD_BIOMETRIC_PURPOSE     0x0400u
#define WINBIO_BIR_FIELD_QUALITY               0x1000u
#define ELISH_FP_ENROLL_SAMPLES                     26u

/* Exact Windows SDK winbio_types.h / winbio_ioctl.h binary layouts */
typedef struct _ELISH_WINBIO_VERSION {
    uint32_t MajorVersion;
    uint32_t MinorVersion;
} ELISH_WINBIO_VERSION;

typedef struct _ELISH_WINBIO_REGISTERED_FORMAT {
    uint16_t Owner;
    uint16_t Type;
} ELISH_WINBIO_REGISTERED_FORMAT;

typedef struct _ELISH_WINBIO_BIR_DATA {
    uint32_t Size;
    uint32_t Offset;
} ELISH_WINBIO_BIR_DATA;

typedef struct _ELISH_WINBIO_BIR {
    ELISH_WINBIO_BIR_DATA HeaderBlock;
    ELISH_WINBIO_BIR_DATA StandardDataBlock;
    ELISH_WINBIO_BIR_DATA VendorDataBlock;
    ELISH_WINBIO_BIR_DATA SignatureBlock;
} ELISH_WINBIO_BIR;

typedef struct _ELISH_WINBIO_BIR_HEADER {
    uint16_t ValidFields;
    uint8_t  HeaderVersion;
    uint8_t  PatronHeaderVersion;
    uint8_t  DataFlags;
    uint32_t Type;
    uint8_t  Subtype;
    uint8_t  Purpose;
    uint8_t  DataQuality;
    int64_t  CreationDate;
    struct {
        int64_t BeginDate;
        int64_t EndDate;
    } ValidityPeriod;
    ELISH_WINBIO_REGISTERED_FORMAT BiometricDataFormat;
    ELISH_WINBIO_REGISTERED_FORMAT ProductId;
} ELISH_WINBIO_BIR_HEADER;

typedef struct _ELISH_WINBIO_SENSOR_ATTRIBUTES {
    uint32_t          PayloadSize;
    int32_t           WinBioHresult;
    ELISH_WINBIO_VERSION WinBioVersion;
    uint32_t          SensorType;
    uint32_t          SensorSubType;
    uint32_t          Capabilities;
    uint16_t          ManufacturerName[WINBIO_MAX_STRING_LEN];
    uint16_t          ModelName[WINBIO_MAX_STRING_LEN];
    uint16_t          SerialNumber[WINBIO_MAX_STRING_LEN];
    ELISH_WINBIO_VERSION FirmwareVersion;
    uint32_t          SupportedFormatEntries;
    ELISH_WINBIO_REGISTERED_FORMAT SupportedFormat[1];
} ELISH_WINBIO_SENSOR_ATTRIBUTES;

typedef struct _ELISH_WINBIO_BLANK_PAYLOAD {
    uint32_t PayloadSize;
    int32_t  WinBioHresult;
} ELISH_WINBIO_BLANK_PAYLOAD;

typedef struct _ELISH_WINBIO_DIAGNOSTICS {
    uint32_t PayloadSize;
    int32_t  WinBioHresult;
    uint32_t SensorStatus;
    uint32_t VendorDiagnosticsSize;
    uint8_t  VendorDiagnostics[1];
} ELISH_WINBIO_DIAGNOSTICS;

typedef struct _ELISH_WINBIO_CALIBRATION_INFO {
    uint32_t PayloadSize;
    int32_t  WinBioHresult;
    uint32_t CalibrationDataSize;
    uint8_t  CalibrationData[1];
} ELISH_WINBIO_CALIBRATION_INFO;

typedef struct _ELISH_WINBIO_CAPTURE_PARAMETERS {
    uint32_t PayloadSize;
    uint8_t  Purpose;
    ELISH_WINBIO_REGISTERED_FORMAT Format;
    ELISH_GUID  VendorFormat;
    uint8_t  Flags;
} ELISH_WINBIO_CAPTURE_PARAMETERS;

typedef struct _ELISH_WINBIO_CAPTURE_DATA {
    uint32_t PayloadSize;
    int32_t  WinBioHresult;
    uint32_t SensorStatus;
    uint32_t RejectDetail;
    uint32_t CaptureDataSize; /* WINBIO_DATA.Size */
    uint8_t  CaptureDataBytes[1]; /* WINBIO_DATA.Data (ELISH_FP_CAPTURE_BIR follows) */
} ELISH_WINBIO_CAPTURE_DATA;

/* Packed vendor structs shared by the elish device and WBF engine. */
#pragma pack(push, 1)

#define ELISH_FP_MAX_DATABASE_BYTES (8u * 1024u * 1024u)
#define ELISH_FP_MAX_CANDIDATES     25u

typedef struct _ELISH_FP_CAPTURE_TOKEN {
    uint32_t PayloadSize;
    uint32_t Purpose;
    ELISH_GUID  Nonce;
} ELISH_FP_CAPTURE_TOKEN;

typedef struct _ELISH_FP_CAPTURE_BIR {
    ELISH_WINBIO_BIR        Bir;
    ELISH_WINBIO_BIR_HEADER Header;
    ELISH_FP_CAPTURE_TOKEN    Token;
} ELISH_FP_CAPTURE_BIR;

typedef struct _ELISH_FP_SENSOR_INFO {
    uint32_t PayloadSize;
    uint32_t Width;
    uint32_t Height;
    uint32_t MaxEnrollments;
} ELISH_FP_SENSOR_INFO;

typedef struct _ELISH_FP_BEGIN_ENROLL {
    uint32_t PayloadSize;
    uint32_t SubFactor;
} ELISH_FP_BEGIN_ENROLL;

typedef struct _ELISH_FP_ENROLL_STATUS {
    uint32_t PayloadSize;
    uint32_t Remaining;
    uint32_t TemplateId;
    uint32_t FingerId;
    int32_t  WinBioHresult;
    uint32_t RejectDetail;
} ELISH_FP_ENROLL_STATUS;

typedef struct _ELISH_FP_ENROLL_COMMIT {
    uint32_t PayloadSize;
    uint32_t TemplateId;
    uint32_t FingerId;
    uint32_t DatabaseBytes;
} ELISH_FP_ENROLL_COMMIT;

#define ELISH_FP_MATCH_FLAG_ALLOW_PRUNE 0x00000001u

typedef struct _ELISH_FP_MATCH_REQUEST {
    ELISH_FP_CAPTURE_TOKEN Token;
    uint32_t          CandidateCount;
    uint32_t          Flags;
} ELISH_FP_MATCH_REQUEST;

typedef struct _ELISH_FP_MATCH_CANDIDATE {
    uint32_t FingerId;
    uint32_t DatabaseBytes;
} ELISH_FP_MATCH_CANDIDATE;

typedef struct _ELISH_FP_IDENTIFY_RESULT {
    uint32_t PayloadSize;
    uint32_t Matched;
    uint32_t FingerId;
    uint32_t TemplateId;
    uint32_t CandidateIndex;
    uint32_t RejectDetail;
} ELISH_FP_IDENTIFY_RESULT;

typedef struct _ELISH_FP_ENROLLMENT_RECORD {
    uint32_t TemplateId;
    uint32_t FingerId;
} ELISH_FP_ENROLLMENT_RECORD;

#pragma pack(pop)

#if defined(_KERNEL_MODE)
#define ELISH_ABI_ASSERT(condition,message) C_ASSERT(condition)
#else
#define ELISH_ABI_ASSERT(condition,message) _Static_assert(condition,message)
#endif
ELISH_ABI_ASSERT(sizeof(ELISH_WINBIO_BLANK_PAYLOAD) == 8, "RESET ABI");
ELISH_ABI_ASSERT(sizeof(ELISH_WINBIO_DIAGNOSTICS) == 20, "diagnostics ABI");
ELISH_ABI_ASSERT(sizeof(ELISH_WINBIO_BIR_HEADER) == 48, "BIR header ABI");
ELISH_ABI_ASSERT(sizeof(ELISH_WINBIO_CAPTURE_PARAMETERS) == 32, "capture parameters ABI");
ELISH_ABI_ASSERT(offsetof(ELISH_WINBIO_CAPTURE_DATA, CaptureDataBytes) == 20, "capture ABI");
ELISH_ABI_ASSERT(sizeof(ELISH_FP_CAPTURE_BIR) == 104, "capture BIR ABI");
ELISH_ABI_ASSERT(sizeof(ELISH_FP_ENROLL_STATUS) == 24, "update ABI");
ELISH_ABI_ASSERT(sizeof(ELISH_FP_ENROLL_COMMIT) == 16, "commit ABI");

#endif /* ELISH_FINGERPRINT_H */
