#pragma once
/* Internal device controls only. No arbitrary rail, bus address or voltage. */
#define ELISH_CAM_LDO     CTL_CODE(FILE_DEVICE_BATTERY, 0xB42, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define ELISH_CAM_BUS_NAME L"\\DosDevices\\ElishCameraPower"
typedef struct _ELISH_CAM_LDO_REQUEST {
    USHORT Base;
    USHORT Millivolts;
    UCHAR Enable;
    UCHAR Ready;
} ELISH_CAM_LDO_REQUEST;

/* PM8008 only. All camera modules share the I2C15 bus owner. */
#define CAM_FRONT_DVDD 0x4000u /* L1 */
#define CAM_FRONT_AVDD 0x4400u /* L5 */
#define CAM_REAR_DVDD  0x4100u /* L2 */
#define CAM_DEPTH_AVDD 0x4200u /* L3, Hi556. DVDD is supplied by PEP L2C. */
#define CAM_REAR_AF    0x4300u /* L4, CN3927V */
#define CAM_REAR_AVDD  0x4600u /* L7 */
static __inline USHORT ElishCameraMillivolts(USHORT base)
{
    switch (base) {
    case CAM_FRONT_DVDD: case CAM_REAR_DVDD: return 1200;
    case CAM_DEPTH_AVDD: case CAM_FRONT_AVDD: case CAM_REAR_AVDD: case CAM_REAR_AF: return 2800;
    default: return 0;
    }
}
