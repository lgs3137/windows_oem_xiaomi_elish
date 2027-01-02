/* Elish OV8856 and OV13B10. Both sensors use packed MIPI RAW10. */
#pragma once

#define ELISHCAM_DEVICE_TYPE     0x8C05
#define ELISHCAM_CTL(fn, m)      CTL_CODE(ELISHCAM_DEVICE_TYPE, (fn), (m), (FILE_READ_ACCESS | FILE_WRITE_ACCESS))

#define IOCTL_ELISHCAM_START      ELISHCAM_CTL(0x800, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_STOP       ELISHCAM_CTL(0x801, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_SET_CTRL   ELISHCAM_CTL(0x802, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_GET_FRAME  ELISHCAM_CTL(0x803, METHOD_OUT_DIRECT)
#define IOCTL_ELISHCAM_GET_STATUS ELISHCAM_CTL(0x804, METHOD_BUFFERED)

#define ELISHCAM_IF_VERSION      1u

#define IOCTL_ELISHCAM_DIAG ELISHCAM_CTL(0x805, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_PROBE_ID ELISHCAM_CTL(0x806, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_CLOCKS ELISHCAM_CTL(0x807, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_RX ELISHCAM_CTL(0x808, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_MAP ELISHCAM_CTL(0x809, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_MAP_INSPECT ELISHCAM_CTL(0x80A, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_CLOCKS_IFE1 ELISHCAM_CTL(0x80B, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_RX_IFE1 ELISHCAM_CTL(0x80C, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_GET_FRAME_IFE1 ELISHCAM_CTL(0x80D, METHOD_OUT_DIRECT)
#define IOCTL_ELISHCAM_CLOCKS_IFE1_CAPTURE ELISHCAM_CTL(0x80E, METHOD_BUFFERED)
/* Kernel AVStream worker only. Single completed DMA per request, idle timeout. */
#define IOCTL_ELISHCAM_PREVIEW_IFE1 ELISHCAM_CTL(0x80F, METHOD_OUT_DIRECT)
#define IOCTL_ELISHCAM_REAR_ID      ELISHCAM_CTL(0x810, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_REAR_MODE    ELISHCAM_CTL(0x811, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_REAR_RX      ELISHCAM_CTL(0x812, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_REAR_FRAME   ELISHCAM_CTL(0x813, METHOD_OUT_DIRECT)
#define IOCTL_ELISHCAM_REAR_PREVIEW ELISHCAM_CTL(0x814, METHOD_OUT_DIRECT)
#define IOCTL_ELISHCAM_DEPTH_ID      ELISHCAM_CTL(0x815, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_DEPTH_MODE    ELISHCAM_CTL(0x816, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_DEPTH_RX      ELISHCAM_CTL(0x817, METHOD_BUFFERED)
#define IOCTL_ELISHCAM_DEPTH_FRAME   ELISHCAM_CTL(0x818, METHOD_OUT_DIRECT)
#define IOCTL_ELISHCAM_DEPTH_BIN_PREVIEW ELISHCAM_CTL(0x81a, METHOD_OUT_DIRECT) /* 0x819 retired (full-size preview) */
/* Only the kernel preview uses sensor binning. */
#define ELISHCAM_DEPTH_BIN_WIDTH 1296u
#define ELISHCAM_DEPTH_BIN_HEIGHT 972u
#define ELISHCAM_DEPTH_BIN_STRIDE 1632u
#define ELISHCAM_DEPTH_BIN_BYTES (ELISHCAM_DEPTH_BIN_STRIDE * ELISHCAM_DEPTH_BIN_HEIGHT)
#define ELISHCAM_DEPTH_WIDTH 2592u
#define ELISHCAM_DEPTH_HEIGHT 1944u
#define ELISHCAM_DEPTH_STRIDE 3248u
#define ELISHCAM_DEPTH_BYTES (ELISHCAM_DEPTH_STRIDE * ELISHCAM_DEPTH_HEIGHT)
/* Optional kernel-only input on REAR_PREVIEW. The returned reserved[0..3]
 * give lens DAC, contrast, completed track cycles and phase (0 tracking,
 * 1 manual/locked, 2 scanning, 3 low contrast). */
#define ELISH_FOCUS_AUTO 0xffffffffu
#define ELISH_FOCUS_MAX 853u
#define ELISHCAM_REAR_WIDTH 2104u
#define ELISHCAM_REAR_HEIGHT 1560u
#define ELISHCAM_REAR_STRIDE 2640u
#define ELISHCAM_REAR_BYTES (ELISHCAM_REAR_STRIDE * ELISHCAM_REAR_HEIGHT)
#define ELISHCAM_WIDTH 1632u
#define ELISHCAM_HEIGHT 1224u
#define ELISHCAM_STRIDE (((ELISHCAM_WIDTH * 10u / 8u) + 15u) & ~15u)
#define ELISHCAM_BYTES (ELISHCAM_STRIDE * ELISHCAM_HEIGHT)
/* Reserved user control ABI. Preview AE uses lines 300..1800, analogue 128..1984. */
typedef struct _ELISHCAM_CTRL {
    unsigned long exposure_lines;
    unsigned long analog_gain;
    unsigned long digital_gain;
    unsigned long reserved;
} ELISHCAM_CTRL;

#define ELISHCAM_KEEP            0xFFFFFFFFu

typedef struct _ELISHCAM_FRAME_HDR {
    unsigned long version;          /* ELISHCAM_IF_VERSION */
    unsigned long seq;              /* 1, 2, 3 ... */
    unsigned long width, height;    /* native capture dimensions */
    unsigned long bpl;              /* bytes per line including padding */
    unsigned long bytes;            /* data bytes after the header */
    unsigned long long qpc_time;    /* KeQueryPerformanceCounter at frame done */
    unsigned long exposure_lines, analog_gain, digital_gain;
    unsigned long reserved[5];
} ELISHCAM_FRAME_HDR;

#define ELISHCAM_STATE_IDLE      0u
#define ELISHCAM_STATE_STARTING  1u
#define ELISHCAM_STATE_STREAMING 2u
#define ELISHCAM_STATE_STOPPING  3u
#define ELISHCAM_STATE_FAILED    4u

typedef struct _ELISHCAM_STATUS {
    unsigned long version;
    unsigned long state;            /* ELISHCAM_STATE_* */
    unsigned long frames;           /* frames delivered since start */
    unsigned long drops;            /* frames done while the copy was still busy / out of order */
    unsigned long csid_errors;      /* CSID rx error irqs seen */
    unsigned long fps_x10;          /* measured over the last second */
    unsigned long exposure_lines, analog_gain, digital_gain;
    unsigned long last_error;       /* NTSTATUS of a failed start */
    char          message[128];     /* last state message */
} ELISHCAM_STATUS;
