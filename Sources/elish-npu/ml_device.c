/* Compatibility for existing elish WinML clients. Called under the FastRPC lock. */
#include "elish_sensors.h"
#include "elish_ml.h"
#include "npu.h"

static u32 module;
static struct {
    u32 shape[4];
    u8 left[64][256], packed[64][128][4];
} request;
static struct {
    u32 stats[4];
    ELISH_ML_OUTPUT product;
} response;

static s32 PrepareModule(void)
{
    const u32 powerSizes[] = {4, 8};
    u32 level[2] = {1}, power[2] = {0};
    s32 rc;
    if (!module) {
        rc = cdsp_rpc_open("elish_npu", &module);
        if (rc || !module) { module = 0; return rc ? rc : -1; }
    }
    /* Other clients may have powered the vector unit down between jobs. */
    rc = cdsp_rpc_call(module, 0, powerSizes, 1, 1, (u8 *)level, (u8 *)power, 2000);
    if (rc || power[0]) return rc ? rc : -1;
    return 0;
}

s32 elish_reduce(const ELISH_REDUCE_INPUT *input, ELISH_REDUCE_OUTPUT *output)
{
    static const u32 lengths[] = {8, sizeof input->values, 16, sizeof *output};
    struct { u32 stats[4]; ELISH_REDUCE_OUTPUT tile; } reply = {0};
    s32 rc = PrepareModule();
    if (rc) return rc;
    rc = cdsp_rpc_call(module, 3, lengths, 2, 2, (const u8 *)input, (u8 *)&reply, 2000);
    if (rc || reply.stats[3]) return rc ? rc : -1;
    RtlCopyMemory(output, &reply.tile, sizeof *output);
    return 0;
}

s32 elish_matmul(const ELISH_ML_INPUT *input, ELISH_ML_OUTPUT *output)
{
    static const u32 lengths[] = {12, sizeof request.left, sizeof request.packed, 16, sizeof response.product};
    s32 rc = PrepareModule();
    if (rc) return rc;
    request.shape[0] = 64;
    request.shape[1] = 256;
    request.shape[2] = 1;
    RtlCopyMemory(request.left, input->a, sizeof request.left);
    for (u32 k = 0; k < 256; ++k)
        for (u32 j = 0; j < 128; ++j)
            request.packed[k / 4][j][k % 4] = input->b[k][j];
    rc = cdsp_rpc_call(module, 1, lengths, 3, 2, (const u8 *)&request, (u8 *)&response, 2000);
    if (rc || !response.stats[1] || response.stats[3]) return rc ? rc : -1;
    RtlCopyMemory(output, &response.product, sizeof *output);
    return 0;
}

// g_Lock protects both the shared CDSP module and this reply storage.
s32 elish_vector(const ELISH_VECTOR_INPUT *input, ELISH_VECTOR_OUTPUT *output)
{
    static const u32 lengths[] = {sizeof input->config, sizeof input->values, 16, sizeof *output};
    static struct { u32 stats[4]; ELISH_VECTOR_OUTPUT tile; } reply;
    s32 rc = PrepareModule();
    if (rc) return rc;
    rc = cdsp_rpc_call(module, 4, lengths, 2, 2, (const u8 *)input, (u8 *)&reply, 2000);
    if (rc || !reply.stats[1] || reply.stats[3]) return rc ? rc : -1;
    RtlCopyMemory(output, &reply.tile, sizeof *output);
    return 0;
}
