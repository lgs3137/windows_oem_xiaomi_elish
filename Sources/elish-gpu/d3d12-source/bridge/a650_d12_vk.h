/*
 * a650_d12_vk.h - Real Hardware D3D12 Execution Backend over dxil-spirv + Turnip Vulkan 1.3
 *
 * Dynamically loads native Mesa Turnip (`vulkan_freedreno.dll`) directly on Adreno 650
 * hardware and compiles D3D12 DXBC (SM 5.x) & DXIL (SM 6.x) shaders via Valve's
 * `dxil-spirv` into SPIR-V 1.3+ for native Adreno 650 execution.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>
#include <d3d12umddi.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct A650VkDevice A650VkDevice;
typedef struct A650VkHeap A650VkHeap;
typedef struct A650VkResource A650VkResource;
typedef struct A650VkRootSig A650VkRootSig;
typedef struct A650VkShader A650VkShader;
typedef struct A650VkPso A650VkPso;
typedef struct A650VkCmdList A650VkCmdList;
typedef struct A650VkFence A650VkFence;
typedef struct A650VkQueryHeap A650VkQueryHeap;
typedef struct A650VkCmdSig A650VkCmdSig;

typedef enum A650VkDescKind {
    A650_VK_DESC_NONE = 0,
    A650_VK_DESC_CBV,
    A650_VK_DESC_SRV_IMAGE,
    A650_VK_DESC_SRV_BUFFER,
    A650_VK_DESC_SRV_TEXEL,
    A650_VK_DESC_UAV_IMAGE,
    A650_VK_DESC_UAV_BUFFER,
    A650_VK_DESC_UAV_TEXEL,
    A650_VK_DESC_RTV,
    A650_VK_DESC_DSV,
    A650_VK_DESC_SAMPLER,
} A650VkDescKind;

/* Stored inline inside each 128-byte descriptor slot in A650D12DescriptorHeap */
typedef struct A650VkDescriptor {
    uint32_t        kind;         /* A650VkDescKind */
    uint32_t        width;
    uint32_t        height;
    uint32_t        pitch;
    uint32_t        bpp;
    uint32_t        mipLevel;
    uint32_t        arraySlice;
    DXGI_FORMAT     format;
    uint64_t        gpuVa;
    uint64_t        byteOffset;
    uint64_t        byteSize;
    void           *cpuVa;
    A650VkResource *res;
    VkImageView     imageView;
    VkBufferView    bufferView;
    VkSampler       sampler;
    VkBuffer        buffer;
} A650VkDescriptor;

typedef struct A650VkElemLayout {
    UINT numElements;
    D3D12DDIARG_INPUT_ELEMENT_DESC *elements;
} A650VkElemLayout;

typedef struct A650VkBlendState {
    D3D12DDI_BLEND_DESC_0010 desc;
} A650VkBlendState;

typedef struct A650VkDepthStencilState {
    D3D12DDI_DEPTH_STENCIL_DESC_0025 desc;
} A650VkDepthStencilState;

typedef struct A650VkRasterizerState {
    D3D12DDI_RASTERIZER_DESC_0010 desc;
} A650VkRasterizerState;

/* Format conversion helpers */
VkFormat A650VkFormatFromDxgi(DXGI_FORMAT fmt);
VkFormat A650VkTypelessToConcrete(DXGI_FORMAT fmt);
int      A650VkFormatIsDepth(DXGI_FORMAT fmt);
int      A650VkFormatHasStencil(DXGI_FORMAT fmt);
uint32_t A650VkFormatBlockSize(DXGI_FORMAT fmt);
uint32_t A650VkFormatBlockDim(DXGI_FORMAT fmt);

/* Device lifecycle */
A650VkDevice *A650VkDeviceCreate(void);
void          A650VkDeviceDestroy(A650VkDevice *vk);

/* Heaps & Resources */
A650VkHeap *A650VkHeapCreate(A650VkDevice *vk, uint64_t size, int isPrimary,
                             uint64_t *outGpuVa, void **outCpuVa);
void        A650VkHeapDestroy(A650VkDevice *vk, A650VkHeap *hp);

A650VkResource *A650VkResourceCreate(A650VkDevice *vk, A650VkHeap *hp,
                                     const D3D12DDIARG_CREATERESOURCE_0003 *desc,
                                     uint64_t heapOffset, uint32_t rowPitch,
                                     void *primaryCpuVa, uint32_t primaryPitch);
void            A650VkResourceDestroy(A650VkDevice *vk, A650VkResource *res);
uint64_t        A650VkResourceGetGpuVa(const A650VkResource *res);

/* Descriptor Heap Registration (so GPU descriptor handles resolve back to CPU slots) */
void A650VkRegisterDescHeap(A650VkDevice *vk, uint64_t gpuBase, void *cpuBase,
                            uint32_t count, uint32_t stride);
void A650VkUnregisterDescHeap(A650VkDevice *vk, uint64_t gpuBase);

/* Views & Samplers */
void A650VkInitSrv(A650VkDevice *vk, A650VkResource *res,
                   const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *args,
                   A650VkDescriptor *out);
void A650VkInitUav(A650VkDevice *vk, A650VkResource *res,
                   const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *args,
                   A650VkDescriptor *out);
void A650VkInitCbv(A650VkDevice *vk,
                   const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC *args,
                   A650VkDescriptor *out);
void A650VkInitRtv(A650VkDevice *vk, A650VkResource *res,
                   const D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 *args,
                   A650VkDescriptor *out);
void A650VkInitDsv(A650VkDevice *vk, A650VkResource *res,
                   const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *args,
                   A650VkDescriptor *out);
void A650VkInitSampler(A650VkDevice *vk,
                       const D3D12DDIARG_CREATE_SAMPLER *args,
                       A650VkDescriptor *out);

/* Root Signature, Shaders, Pipelines, Queries, Command Signatures */
A650VkRootSig *A650VkRootSigCreate(A650VkDevice *vk,
                                   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0013 *args);
void           A650VkRootSigDestroy(A650VkDevice *vk, A650VkRootSig *rs);

/* stage: 0=VS, 1=PS, 2=GS, 3=HS, 4=DS, 5=CS */
A650VkShader *A650VkShaderCreate(A650VkDevice *vk, int stage,
                                 const D3D12DDIARG_CREATE_SHADER_0026 *args);
void          A650VkShaderDestroy(A650VkDevice *vk, A650VkShader *sh);

A650VkPso *A650VkPsoCreate(A650VkDevice *vk,
                           const D3D12DDIARG_CREATE_PIPELINE_STATE_0033 *args,
                           A650VkRootSig *rs,
                           A650VkShader *vs, A650VkShader *ps,
                           A650VkShader *gs, A650VkShader *hs,
                           A650VkShader *ds, A650VkShader *cs,
                           const A650VkElemLayout *elem,
                           const A650VkBlendState *blend,
                           const A650VkDepthStencilState *depthStencil,
                           const A650VkRasterizerState *rast);
void       A650VkPsoDestroy(A650VkDevice *vk, A650VkPso *pso);

A650VkQueryHeap *A650VkQueryHeapCreate(A650VkDevice *vk,
                                       const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *args);
void             A650VkQueryHeapDestroy(A650VkDevice *vk, A650VkQueryHeap *qh);

A650VkCmdSig *A650VkCmdSigCreate(const D3D12DDIARG_CREATE_COMMAND_SIGNATURE_0001 *args);
void          A650VkCmdSigDestroy(A650VkCmdSig *cs);

/* Timeline Fences */
A650VkFence *A650VkFenceCreate(A650VkDevice *vk, uint64_t initialValue);
void         A650VkFenceDestroy(A650VkDevice *vk, A650VkFence *f);
void         A650VkQueueSignalFence(A650VkDevice *vk, A650VkFence *f, uint64_t val);
void         A650VkQueueWaitFence(A650VkDevice *vk, A650VkFence *f, uint64_t val);

/* Command Lists */
A650VkCmdList *A650VkCmdListCreate(A650VkDevice *vk, int isBundle);
void           A650VkCmdListDestroy(A650VkDevice *vk, A650VkCmdList *cl);
void           A650VkCmdListReset(A650VkDevice *vk, A650VkCmdList *cl);
void           A650VkCmdListClose(A650VkDevice *vk, A650VkCmdList *cl);
void           A650VkCmdExecuteBundle(A650VkDevice *vk, A650VkCmdList *primaryCl, A650VkCmdList *bundleCl);
void A650VkCmdSetPredication(A650VkDevice *vk, A650VkCmdList *cl,
                             A650VkResource *res, uint64_t offset,
                             D3D12DDI_PREDICATION_OP op);
void A650VkCmdSetSoTargets(A650VkDevice *vk, A650VkCmdList *cl,
                           UINT startSlot, UINT numViews,
                           const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW *views);
void A650VkCmdSetSamplePositions(A650VkDevice *vk, A650VkCmdList *cl,
                                 UINT numSamplesPerPixel, UINT numPixels,
                                 const D3D12DDI_SAMPLE_POSITION *positions);
void A650VkCmdSetViewInstanceMask(A650VkCmdList *cl, UINT mask);
void A650VkQueueUpdateTileMappings(A650VkDevice *vk, A650VkResource *res,
                                   UINT numRegions,
                                   const D3D12DDI_TILED_RESOURCE_COORDINATE *coords,
                                   const D3D12DDI_TILE_REGION_SIZE *sizes,
                                   A650VkHeap *heap, UINT numRanges,
                                   const D3D12DDI_TILE_RANGE_FLAGS *rangeFlags,
                                   const UINT *heapOffsets, const UINT *tileCounts);
void A650VkQueueCopyTileMappings(A650VkDevice *vk,
                                 A650VkResource *dstRes, const D3D12DDI_TILED_RESOURCE_COORDINATE *dstCoord,
                                 A650VkResource *srcRes, const D3D12DDI_TILED_RESOURCE_COORDINATE *srcCoord,
                                 const D3D12DDI_TILE_REGION_SIZE *size);
void A650VkCmdCopyTiles(A650VkDevice *vk, A650VkCmdList *cl,
                        A650VkResource *tiledRes,
                        const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                        const D3D12DDI_TILE_REGION_SIZE *size,
                        A650VkResource *bufRes, uint64_t bufOffset,
                        D3D12DDI_TILE_COPY_FLAGS flags);

void A650VkCmdSetPso(A650VkCmdList *cl, A650VkPso *pso);
void A650VkCmdSetRootSig(A650VkCmdList *cl, int isCompute, A650VkRootSig *rs);
void A650VkCmdSetRoot32BitConsts(A650VkCmdList *cl, int isCompute,
                                 UINT rootParamIdx, UINT numVals,
                                 const void *srcData, UINT destOffsetWords);
void A650VkCmdSetRootBufView(A650VkDevice *vk, A650VkCmdList *cl, int isCompute,
                             UINT rootParamIdx, uint64_t gpuVa);
void A650VkCmdSetRootDescTable(A650VkDevice *vk, A650VkCmdList *cl, int isCompute,
                               UINT rootParamIdx, uint64_t gpuHandle);
void A650VkCmdSetTopology(A650VkCmdList *cl, D3D12DDI_PRIMITIVE_TOPOLOGY topo);
void A650VkCmdSetViewports(A650VkCmdList *cl, UINT count, const D3D12DDI_VIEWPORT *vps);
void A650VkCmdSetScissors(A650VkCmdList *cl, UINT count, const D3D12DDI_RECT *rects);
void A650VkCmdSetBlendFactor(A650VkCmdList *cl, const FLOAT factor[4]);
void A650VkCmdSetStencilRef(A650VkCmdList *cl, UINT ref);
void A650VkCmdSetDepthBounds(A650VkCmdList *cl, FLOAT minD, FLOAT maxD);
void A650VkCmdSetIndexBuffer(A650VkDevice *vk, A650VkCmdList *cl,
                             const D3D12DDI_INDEX_BUFFER_VIEW *view);
void A650VkCmdSetVertexBuffers(A650VkDevice *vk, A650VkCmdList *cl,
                               UINT startSlot, UINT numViews,
                               const D3D12DDI_VERTEX_BUFFER_VIEW *views);
void A650VkCmdSetRenderTargets(A650VkDevice *vk, A650VkCmdList *cl,
                               UINT numRtv, const A650VkDescriptor *rtvs,
                               const A650VkDescriptor *dsv);
void A650VkCmdClearRtv(A650VkDevice *vk, A650VkCmdList *cl,
                       const A650VkDescriptor *rtv, const FLOAT color[4],
                       UINT numRects, const D3D12DDI_RECT *rects);
void A650VkCmdClearDsv(A650VkDevice *vk, A650VkCmdList *cl,
                       const A650VkDescriptor *dsv, UINT clearFlags,
                       FLOAT depth, UINT8 stencil);
void A650VkCmdClearUavUint(A650VkDevice *vk, A650VkCmdList *cl,
                           const A650VkDescriptor *uav, A650VkResource *res,
                           const UINT vals[4]);
void A650VkCmdClearUavFloat(A650VkDevice *vk, A650VkCmdList *cl,
                            const A650VkDescriptor *uav, A650VkResource *res,
                            const FLOAT vals[4]);
void A650VkCmdDraw(A650VkDevice *vk, A650VkCmdList *cl,
                   UINT vertCount, UINT instCount, UINT startVert, UINT startInst);
void A650VkCmdDrawIndexed(A650VkDevice *vk, A650VkCmdList *cl,
                          UINT idxCount, UINT instCount, UINT startIdx,
                          INT baseVert, UINT startInst);
void A650VkCmdDispatch(A650VkDevice *vk, A650VkCmdList *cl, UINT gx, UINT gy, UINT gz);
void A650VkCmdExecuteIndirect(A650VkDevice *vk, A650VkCmdList *cl,
                              A650VkCmdSig *sig, UINT maxCmds,
                              A650VkResource *argRes, uint64_t argOff);
void A650VkCmdCopyBufferRegion(A650VkDevice *vk, A650VkCmdList *cl,
                               A650VkResource *dst, uint64_t dstOff,
                               A650VkResource *src, uint64_t srcOff, uint64_t bytes);
void A650VkCmdCopyTextureRegion(A650VkDevice *vk, A650VkCmdList *cl,
                                A650VkResource *dst, uint64_t dstOff,
                                D3D12DDIARG_PLACED_RESOURCE dstLoc,
                                UINT dstX, UINT dstY, UINT dstZ,
                                A650VkResource *src, uint64_t srcOff,
                                D3D12DDIARG_PLACED_RESOURCE srcLoc,
                                const D3D12DDI_BOX *srcBox);
void A650VkCmdCopyResource(A650VkDevice *vk, A650VkCmdList *cl,
                           A650VkResource *dst, A650VkResource *src);
void A650VkCmdResolveSubresource(A650VkDevice *vk, A650VkCmdList *cl,
                                 A650VkResource *dst, UINT dstSub,
                                 A650VkResource *src, UINT srcSub);
void A650VkCmdResourceBarrier(A650VkDevice *vk, A650VkCmdList *cl,
                              UINT count, const D3D12DDIARG_RESOURCE_BARRIER_0022 *barriers,
                              A650VkResource *const *resolvedResources);
void A650VkCmdWriteBufferImmediate(A650VkDevice *vk, A650VkCmdList *cl,
                                   UINT count,
                                   const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *params);
void A650VkCmdBeginEndQuery(A650VkDevice *vk, A650VkCmdList *cl,
                            A650VkQueryHeap *qh, D3D12DDI_QUERY_TYPE type,
                            UINT index, int isEnd);
void A650VkCmdResolveQueryData(A650VkDevice *vk, A650VkCmdList *cl,
                               A650VkQueryHeap *qh, UINT startIdx, UINT count,
                               A650VkResource *dst, uint64_t dstOff);

/* Queue execution & Present readback to WDDM scanout BO */
int  A650VkQueueExecute(A650VkDevice *vk, UINT count, A650VkCmdList *const *lists);
void A650VkPresentSyncToScanout(A650VkDevice *vk, A650VkResource *src);

#ifdef __cplusplus
}
#endif
