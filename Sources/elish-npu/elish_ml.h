#pragma once
#include "npu.h"
// Row-major, no zero points. No pointers or addresses cross the ABI.
#define ELISH_QUERY_ML CTL_CODE(FILE_DEVICE_UNKNOWN,0x802,METHOD_BUFFERED,FILE_READ_ACCESS)
typedef struct { unsigned int version, ready, completed, failed; } ELISH_ML_STATUS;
#define ELISH_MATMUL CTL_CODE(FILE_DEVICE_UNKNOWN,0x801,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
typedef struct { unsigned char a[64][256], b[256][128]; } ELISH_ML_INPUT;
typedef struct { int c[64][128]; } ELISH_ML_OUTPUT;

// Fixed-size reduction tiles. Only the WDDM miniport uses this request.
#define ELISH_REDUCE CTL_CODE(FILE_DEVICE_UNKNOWN,0x803,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
typedef struct { unsigned rows, fn, values[128][64]; } ELISH_REDUCE_INPUT;
typedef struct { unsigned values[64]; } ELISH_REDUCE_OUTPUT;

#include "skel/vector_abi.h"
#define ELISH_VECTOR CTL_CODE(FILE_DEVICE_UNKNOWN,0x804,METHOD_BUFFERED,FILE_READ_ACCESS|FILE_WRITE_ACCESS)
