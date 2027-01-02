/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Interface of elish-npu.sys (device \\\\.\\cdsprpc): programs on the compute DSP (Hexagon 698, "NPU") of the Pad 5 Pro. Only the programs that come with
 * the driver can be loaded: the DSP's memory accesses are not limited by the SMMU. */
#pragma once

#define ELISH_CDSP_PATH L"\\\\.\\cdsprpc"

#define NPU_ARGS 8u          /* buffers in one call */
#define NPU_ARGS_EX 16u      /* extended NN ABI; the original 48-byte call stays intact */
#define NPU_POOL 0x400000u   /* data of one call, 4 MB, every buffer starts on a page of its own */
#define NPU_E_SIZE 0x4E50

#define NPU_IOCTL(n) ((0x8000u << 16) | (3u << 14) | ((0x800u + (n)) << 2)) /* buffered, read + write */
#define NPU_IOCTL_STATS NPU_IOCTL(4) /* read-only, does not start firmware */
typedef struct {
    unsigned Version, State;
    unsigned long long TimestampUs, Completed, BusyUs, Cycles;
    unsigned long long LastEndUs, LastBusyUs, LastCycles;
    unsigned long long ReservedBytes, MappedBytes, ActiveBytes, PeakActiveBytes;
} NPU_STATS;

#define NPU_IOCTL_INFO NPU_IOCTL(0) /* out: NPU_INFO */
#define NPU_IOCTL_OPEN NPU_IOCTL(1) /* in: elish_npu, umi_npu or hexagon_nn including the closing 0; out: handle. Starts the DSP */
#define NPU_IOCTL_ENUMERATE_HVX NPU_IOCTL(3) /* no payload, requires one-shot administrator token */
#define NPU_IOCTL_CALL NPU_IOCTL(2) /* in: NPU_CALL + input data; out: result (8 bytes, 0 = good) + output data. Data at multiples of 8 */
#define NPU_IOCTL_CALL_EX NPU_IOCTL(5) /* in: NPU_CALL_EX; permits up to 16 buffers and shipped hexagon_nn */

typedef struct {
    unsigned Version;
    unsigned State; /* 0 = not started yet, 1 = running, 2 = failed until the next restart */
    unsigned StartMs;
    unsigned Calls;
} NPU_INFO;

typedef struct {
    unsigned Handle, Method, Inputs, Outputs;
    unsigned Length[NPU_ARGS];
} NPU_CALL;
typedef struct {
    unsigned Handle, Method, Inputs, Outputs;
    unsigned Length[NPU_ARGS_EX];
} NPU_CALL_EX;

#ifdef _KERNEL_MODE
#define NPU_FOLDER L"\\SystemRoot\\System32\\drivers\\elish-npu\\rpc6\\"
void cdsp_rpc_rx(const unsigned char *, unsigned);
void cdsp_rpc_poll(void);
void cdsp_stats_init(void);
void cdsp_stats_read(NPU_STATS *stats);
BOOLEAN cdsp_rpc_memory(void), cdsp_rpc_start(void);
int cdsp_rpc_open(const char *name, unsigned *h), cdsp_rpc_close(unsigned h);
int cdsp_rpc_call(unsigned h, unsigned method, const unsigned *len, unsigned n_in, unsigned n_out, const unsigned char *in, unsigned char *out, unsigned ms);
#endif
