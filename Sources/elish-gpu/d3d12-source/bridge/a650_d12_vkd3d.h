/*
 * a650_d12_vkd3d.h - Strict TU-isolated pure-C POD ABI between Microsoft WDDM
 * OpenAdapter12 DDI (elish_d3d12umd.cpp, includes <d3d12umddi.h>) and
 * upstream vkd3d-proton (a650_d12_vkd3d.c, includes <vkd3d.h>).
 *
 * ZERO WDK and ZERO D3D12/Vulkan headers are included here so both translation
 * units compile cleanly without DXGI_FORMAT / D3D12_* typedef collisions.
 */
#ifndef A650_D12_VKD3D_H
#define A650_D12_VKD3D_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque handles owned by a650_d12_vkd3d.c */
typedef struct A650Vkd3dDevice    A650Vkd3dDevice;
typedef struct A650Vkd3dQueue     A650Vkd3dQueue;
typedef struct A650Vkd3dAllocator A650Vkd3dAllocator;
typedef struct A650Vkd3dCmdList   A650Vkd3dCmdList;
typedef struct A650Vkd3dHeap      A650Vkd3dHeap;
typedef struct A650Vkd3dResource  A650Vkd3dResource;
typedef struct A650Vkd3dDescHeap  A650Vkd3dDescHeap;
typedef struct A650Vkd3dRootSig   A650Vkd3dRootSig;
typedef struct A650Vkd3dPso       A650Vkd3dPso;
typedef struct A650Vkd3dFence     A650Vkd3dFence;
typedef struct A650Vkd3dQueryHeap A650Vkd3dQueryHeap;
typedef struct A650Vkd3dCmdSig    A650Vkd3dCmdSig;
typedef struct A650Vkd3dPipeLib   A650Vkd3dPipeLib;

/* Normalized D3D12 command list / queue types matching D3D12_COMMAND_LIST_TYPE */
enum {
    A650_CL_TYPE_DIRECT  = 0,
    A650_CL_TYPE_BUNDLE  = 1,
    A650_CL_TYPE_COMPUTE = 2,
    A650_CL_TYPE_COPY    = 3
};

/* Normalized heap properties (matching D3D12_HEAP_TYPE / CPU_PAGE / MEMORY_POOL) */
typedef struct A650D12HeapDesc {
    uint64_t sizeBytes;
    uint64_t alignment;
    uint32_t ddiMemoryPool;      /* 0=L0, 1=L1 */
    uint32_t ddiCpuPageProperty; /* 0=Unknown, 1=NotAvailable, 2=WriteCombine, 3=WriteBack */
    uint32_t ddiHeapFlags;       /* raw D3D12DDI_HEAP_FLAGS */
    uint32_t isPrimary;
} A650D12HeapDesc;

typedef struct A650D12ClearValue {
    uint32_t valid;
    uint32_t format;
    uint32_t isDepth;
    float    color[4];
    float    depth;
    uint8_t  stencil;
} A650D12ClearValue;

typedef struct A650D12ResourceDesc {
    uint32_t dimension;      /* 1=Buffer, 2=Tex1D, 3=Tex2D, 4=Tex3D */
    uint64_t alignment;
    uint64_t width;
    uint32_t height;
    uint16_t depthOrArray;
    uint16_t mipLevels;
    uint32_t format;         /* DXGI_FORMAT */
    uint32_t sampleCount;
    uint32_t sampleQuality;
    uint32_t layout;         /* 0=Unknown, 1=RowMajor, 2=64KB_UndefinedSwizzle, 3=64KB_StandardSwizzle */
    uint32_t d3d12Flags;     /* ALREADY mapped to D3D12_RESOURCE_FLAGS! */
    uint32_t initialState;   /* D3D12_RESOURCE_STATES */
} A650D12ResourceDesc;

typedef struct A650D12InputElement {
    uint32_t inputSlot;
    uint32_t alignedByteOffset;
    uint32_t format;
    uint32_t inputSlotClass;
    uint32_t instanceDataStepRate;
    uint32_t inputRegister;
} A650D12InputElement;

typedef struct A650D12RtBlend {
    uint32_t blendEnable;
    uint32_t logicOpEnable;
    uint32_t srcBlend;
    uint32_t destBlend;
    uint32_t blendOp;
    uint32_t srcBlendAlpha;
    uint32_t destBlendAlpha;
    uint32_t blendOpAlpha;
    uint32_t logicOp;
    uint8_t  writeMask;
} A650D12RtBlend;

typedef struct A650D12BlendDesc {
    uint32_t       alphaToCoverage;
    uint32_t       independentBlend;
    A650D12RtBlend rt[8];
} A650D12BlendDesc;

typedef struct A650D12DepthStencilOp {
    uint32_t failOp;
    uint32_t depthFailOp;
    uint32_t passOp;
    uint32_t func;
    uint8_t  stencilReadMask;
    uint8_t  stencilWriteMask;
} A650D12DepthStencilOp;

typedef struct A650D12DepthStencilDesc {
    uint32_t              depthEnable;
    uint32_t              depthWriteMask;
    uint32_t              depthFunc;
    uint32_t              stencilEnable;
    uint8_t               stencilReadMask;
    uint8_t               stencilWriteMask;
    A650D12DepthStencilOp frontFace;
    A650D12DepthStencilOp backFace;
    uint32_t              depthBoundsTestEnable;
    uint32_t              hasSeparateMasks;
} A650D12DepthStencilDesc;

typedef struct A650D12RasterizerDesc {
    uint32_t fillMode;
    uint32_t cullMode;
    uint32_t frontCounterClockwise;
    int32_t  depthBias;
    float    depthBiasClamp;
    float    slopeScaledDepthBias;
    uint32_t depthClipEnable;
    uint32_t multisampleEnable;
    uint32_t antialiasedLineEnable;
    uint32_t forcedSampleCount;
    uint32_t conservativeRaster;
} A650D12RasterizerDesc;

typedef struct A650D12SoDeclEntry {
    uint32_t    stream;
    const char *semanticName;
    uint32_t    semanticIndex;
    uint8_t     startComponent;
    uint8_t     componentCount;
    uint8_t     outputSlot;
} A650D12SoDeclEntry;

typedef struct A650D12StreamOutputDesc {
    const A650D12SoDeclEntry *entries;
    uint32_t                  numEntries;
    const uint32_t           *bufferStrides;
    uint32_t                  numStrides;
    uint32_t                  rasterizedStream;
} A650D12StreamOutputDesc;

typedef struct A650D12ShaderBytecode {
    const void *code;
    size_t      size;
} A650D12ShaderBytecode;

typedef struct A650D12ViewInstanceLoc {
    uint32_t viewportArrayIndex;
    uint32_t renderTargetArrayIndex;
} A650D12ViewInstanceLoc;

typedef struct A650D12GraphicsPsoDesc {
    A650Vkd3dRootSig             *rootSig;
    A650D12ShaderBytecode         vs;
    A650D12ShaderBytecode         ps;
    A650D12ShaderBytecode         ds;
    A650D12ShaderBytecode         hs;
    A650D12ShaderBytecode         gs;
    A650D12StreamOutputDesc       so;
    A650D12BlendDesc              blend;
    uint32_t                      sampleMask;
    A650D12RasterizerDesc         rasterizer;
    A650D12DepthStencilDesc       depthStencil;
    const A650D12InputElement    *inputElements;
    uint32_t                      numInputElements;
    uint32_t                      ibStripCutValue;
    uint32_t                      primitiveTopologyType;
    uint32_t                      numRenderTargets;
    uint32_t                      rtvFormats[8];
    uint32_t                      dsvFormat;
    uint32_t                      sampleCount;
    uint32_t                      sampleQuality;
    uint32_t                      viewInstanceCount;
    const A650D12ViewInstanceLoc *viewInstanceLocs;
    uint32_t                      viewInstancingFlags;
} A650D12GraphicsPsoDesc;

typedef struct A650D12DescRange {
    uint32_t rangeType;
    uint32_t numDescriptors;
    uint32_t baseShaderRegister;
    uint32_t registerSpace;
    uint32_t flags;
    uint32_t offsetInDescriptorsFromTableStart;
} A650D12DescRange;

typedef struct A650D12RootParam {
    uint32_t               parameterType;
    uint32_t               shaderVisibility;
    uint32_t               numRanges;
    const A650D12DescRange *ranges;
    uint32_t               shaderRegister;
    uint32_t               registerSpace;
    uint32_t               num32BitValues;
    uint32_t               descriptorFlags;
} A650D12RootParam;

typedef struct A650D12StaticSampler {
    uint32_t filter;
    uint32_t addressU;
    uint32_t addressV;
    uint32_t addressW;
    float    mipLODBias;
    uint32_t maxAnisotropy;
    uint32_t comparisonFunc;
    uint32_t borderColor;
    float    minLOD;
    float    maxLOD;
    uint32_t shaderRegister;
    uint32_t registerSpace;
    uint32_t shaderVisibility;
} A650D12StaticSampler;

typedef struct A650D12RootSigDesc {
    uint32_t                    numParameters;
    const A650D12RootParam     *parameters;
    uint32_t                    numStaticSamplers;
    const A650D12StaticSampler *staticSamplers;
    uint32_t                    flags;
} A650D12RootSigDesc;

typedef struct A650D12SrvDesc {
    uint32_t format;
    uint32_t ddiDim;        /* 1=Buf, 2=1D, 3=2D, 4=3D, 5=Cube */
    uint32_t shader4Mapping;
    uint32_t isMultisample;
    uint32_t isArray;
    uint64_t firstElement;
    uint32_t numElements;
    uint32_t structStride;
    uint32_t bufFlags;
    uint32_t mostDetailedMip;
    uint32_t mipLevels;
    uint32_t firstArraySlice;
    uint32_t arraySize;
    uint32_t planeSlice;
    float    minLODClamp;
} A650D12SrvDesc;

typedef struct A650D12UavDesc {
    uint32_t           format;
    uint32_t           ddiDim;
    uint32_t           isArray;
    A650Vkd3dResource *counterRes;
    uint64_t           firstElement;
    uint32_t           numElements;
    uint32_t           structStride;
    uint64_t           counterOffsetBytes;
    uint32_t           bufFlags;
    uint32_t           mipSlice;
    uint32_t           firstArrayOrW;
    uint32_t           arrayOrWSize;
    uint32_t           planeSlice;
} A650D12UavDesc;

typedef struct A650D12RtvDesc {
    uint32_t format;
    uint32_t ddiDim;
    uint32_t isMultisample;
    uint32_t isArray;
    uint64_t firstElement;
    uint32_t numElements;
    uint32_t mipSlice;
    uint32_t firstArrayOrW;
    uint32_t arrayOrWSize;
    uint32_t planeSlice;
} A650D12RtvDesc;

typedef struct A650D12DsvDesc {
    uint32_t format;
    uint32_t ddiDim;
    uint32_t isMultisample;
    uint32_t isArray;
    uint32_t flags;
    uint32_t mipSlice;
    uint32_t firstArraySlice;
    uint32_t arraySize;
} A650D12DsvDesc;

typedef struct A650D12SamplerDesc {
    uint32_t filter;
    uint32_t addressU;
    uint32_t addressV;
    uint32_t addressW;
    float    mipLODBias;
    uint32_t maxAnisotropy;
    uint32_t comparisonFunc;
    float    borderColor[4];
    float    minLOD;
    float    maxLOD;
} A650D12SamplerDesc;

typedef struct A650D12SamplerDesc2 {
    uint32_t filter;
    uint32_t addressU;
    uint32_t addressV;
    uint32_t addressW;
    float    mipLODBias;
    uint32_t maxAnisotropy;
    uint32_t comparisonFunc;
    union {
        float    floatBorderColor[4];
        uint32_t uintBorderColor[4];
    };
    float    minLOD;
    float    maxLOD;
    uint32_t flags;
} A650D12SamplerDesc2;

typedef struct A650D12Barrier {
    uint32_t           type;         /* 0=Transition, 1=Aliasing, 2=UAV */
    uint32_t           flags;
    A650Vkd3dResource *res;          /* Transition/UAV or Aliasing After */
    A650Vkd3dResource *beforeRes;    /* Aliasing Before */
    uint32_t           subresource;
    uint32_t           stateBefore;
    uint32_t           stateAfter;
} A650D12Barrier;

typedef struct A650D12TexCopyLoc {
    A650Vkd3dResource *res;
    uint32_t           isSubresourceIndex;
    uint32_t           subresourceIndex;
    uint64_t           placedOffset;
    uint32_t           format;
    uint32_t           width;
    uint32_t           height;
    uint32_t           depth;
    uint32_t           rowPitch;
} A650D12TexCopyLoc;

typedef struct A650D12Box {
    uint32_t left, top, front, right, bottom, back;
} A650D12Box;

typedef struct A650D12Rect {
    int32_t left, top, right, bottom;
} A650D12Rect;

typedef struct A650D12Viewport {
    float topLeftX, topLeftY, width, height, minDepth, maxDepth;
} A650D12Viewport;

typedef struct A650D12VertexBufferView {
    uint64_t bufferLocation;
    uint32_t sizeInBytes;
    uint32_t strideInBytes;
} A650D12VertexBufferView;

typedef struct A650D12StreamOutputView {
    uint64_t bufferLocation;
    uint64_t sizeInBytes;
    uint64_t bufferFilledSizeLocation;
} A650D12StreamOutputView;

typedef struct A650D12IndirectArgDesc {
    uint32_t type;
    uint32_t slotOrParam;
    uint32_t destOffset32;
    uint32_t num32BitValues;
} A650D12IndirectArgDesc;

typedef struct A650D12TileCoord {
    uint32_t x, y, z, subresource;
} A650D12TileCoord;

typedef struct A650D12TileRegionSize {
    uint32_t numTiles;
    uint32_t useBox;
    uint32_t width;
    uint16_t height;
    uint16_t depth;
} A650D12TileRegionSize;

typedef struct A650D12CapsInfo {
    uint32_t maxFeatureLevel; /* e.g. 0xc100 (12_1) or 0xc000 (12_0) */
    uint32_t highestShaderModel; /* e.g. 0x66 */
    uint32_t resourceBindingTier;
    uint32_t resourceHeapTier;
    uint32_t tiledResourcesTier;
    uint32_t conservativeRasterTier;
    uint32_t programmableSamplePosTier;
    uint32_t viewInstancingTier;
    uint32_t outputMergerLogicOp;
    uint32_t typedUavLoadAdditional;
    uint32_t depthBoundsTest;
    uint32_t waveOps;
    uint32_t waveLaneMin;
    uint32_t waveLaneMax;
    uint32_t totalLaneCount;
} A650D12CapsInfo;

/* Device lifecycle & capabilities */
A650Vkd3dDevice *A650Vkd3dDeviceCreate(void);
void             A650Vkd3dDeviceDestroy(A650Vkd3dDevice *dev);
void             A650Vkd3dDeviceQueryCaps(A650Vkd3dDevice *dev, A650D12CapsInfo *out);
int              A650Vkd3dCheckFormatSupport(A650Vkd3dDevice *dev, uint32_t dxgiFormat,
                                             uint32_t *outSupport1, uint32_t *outSupport2);
int              A650Vkd3dCheckMsaaQualityLevels(A650Vkd3dDevice *dev, uint32_t dxgiFormat,
                                                 uint32_t sampleCount, uint32_t flags,
                                                 uint32_t *outNumQualityLevels);
void             A650Vkd3dDeviceGetResAllocInfo(A650Vkd3dDevice *dev, const A650D12ResourceDesc *desc,
                                                uint64_t *outSize, uint64_t *outAlign);
void             A650Vkd3dResGetAllocInfo(A650Vkd3dDevice *dev, A650Vkd3dResource *res,
                                          uint64_t *outSize, uint64_t *outAlign);

/* Queues, allocators (command pools), command lists, fences */
A650Vkd3dQueue     *A650Vkd3dQueueCreate(A650Vkd3dDevice *dev, uint32_t clType);
void                A650Vkd3dQueueDestroy(A650Vkd3dQueue *q);
void                A650Vkd3dQueueExecute(A650Vkd3dQueue *q, uint32_t count, A650Vkd3dCmdList **lists);
void                A650Vkd3dQueueSignal(A650Vkd3dQueue *q, A650Vkd3dFence *f, uint64_t val, int hasReadbackHeaps);
void                A650Vkd3dQueueWait(A650Vkd3dQueue *q, A650Vkd3dFence *f, uint64_t val);
int                 A650Vkd3dQueueSignalAsync(A650Vkd3dQueue *q, A650Vkd3dFence *f, uint64_t val);
int                 A650Vkd3dQueueWaitAsync(A650Vkd3dQueue *q, A650Vkd3dFence *f, uint64_t val);
void                A650Vkd3dQueueUpdateTileMappings(A650Vkd3dQueue *q, A650Vkd3dResource *res,
                                                     uint32_t numRegions, const A650D12TileCoord *coords,
                                                     const A650D12TileRegionSize *sizes, A650Vkd3dHeap *heap,
                                                     uint32_t numRanges, const uint32_t *rangeFlags,
                                                     const uint32_t *heapOffsets, const uint32_t *tileCounts,
                                                     uint32_t flags);
void                A650Vkd3dQueueCopyTileMappings(A650Vkd3dQueue *q, A650Vkd3dResource *dst,
                                                   const A650D12TileCoord *dstCoord, A650Vkd3dResource *src,
                                                   const A650D12TileCoord *srcCoord, const A650D12TileRegionSize *size,
                                                   uint32_t flags);

A650Vkd3dAllocator *A650Vkd3dAllocatorCreate(A650Vkd3dDevice *dev, uint32_t clType);
void                A650Vkd3dAllocatorDestroy(A650Vkd3dAllocator *a);
void                A650Vkd3dAllocatorReset(A650Vkd3dDevice *dev, A650Vkd3dAllocator *a);

A650Vkd3dCmdList   *A650Vkd3dCmdListCreate(A650Vkd3dDevice *dev, uint32_t clType);
void                A650Vkd3dCmdListDestroy(A650Vkd3dCmdList *cl);
int                 A650Vkd3dCmdListReset(A650Vkd3dCmdList *cl, A650Vkd3dAllocator *alloc, A650Vkd3dPso *pso);
int                 A650Vkd3dCmdListClose(A650Vkd3dCmdList *cl);

A650Vkd3dFence     *A650Vkd3dFenceCreate(A650Vkd3dDevice *dev, uint64_t initialVal);
void                A650Vkd3dFenceDestroy(A650Vkd3dFence *f);
void                A650Vkd3dFenceWaitCpu(A650Vkd3dFence *f, uint64_t val);
uint64_t            A650Vkd3dFenceGetCompletedValue(A650Vkd3dFence *f);
int                 A650Vkd3dFenceSignalCpu(A650Vkd3dFence *f, uint64_t val);
int                 A650Vkd3dFenceSetEvent(A650Vkd3dFence *f, uint64_t val, void *win32Event);
void                A650Vkd3dDeviceWaitIdle(A650Vkd3dDevice *dev);

/* Heaps, resources, primary zero-copy scanout buffer */
A650Vkd3dHeap      *A650Vkd3dHeapCreate(A650Vkd3dDevice *dev, const A650D12HeapDesc *desc);
void                A650Vkd3dHeapDestroy(A650Vkd3dHeap *hp);
void               *A650Vkd3dHeapGetCpuPtr(A650Vkd3dHeap *hp);

A650Vkd3dResource  *A650Vkd3dResCreateCommitted(A650Vkd3dDevice *dev, const A650D12HeapDesc *hpDesc,
                                                const A650D12ResourceDesc *resDesc,
                                                const A650D12ClearValue *clearVal);
A650Vkd3dResource  *A650Vkd3dResCreatePlaced(A650Vkd3dDevice *dev, A650Vkd3dHeap *hp, uint64_t heapOffset,
                                             const A650D12ResourceDesc *resDesc,
                                             const A650D12ClearValue *clearVal);
A650Vkd3dResource  *A650Vkd3dResCreateReserved(A650Vkd3dDevice *dev, const A650D12ResourceDesc *resDesc,
                                               const A650D12ClearValue *clearVal);
/* Sentinel value in A650D12ResourceDesc::layout requesting VK_IMAGE_TILING_OPTIMAL
 * (UBWC 4.0 + Macrotiling) from A650Vkd3dResCreateLinearExternal without changing
 * its C symbol signature. */
#define A650_D12_EXT_LAYOUT_OPTIMAL 0xA6500001u

A650Vkd3dResource  *A650Vkd3dResCreateExternal(A650Vkd3dDevice *dev, const A650D12ResourceDesc *resDesc,
                                               uint32_t importGemName, int useOptimalTiling,
                                               uint32_t *outGemName, uint32_t *outRowPitch,
                                               uint64_t *outTotalSize, uint32_t *outBoOffset);
A650Vkd3dResource  *A650Vkd3dResCreateLinearExternal(A650Vkd3dDevice *dev, const A650D12ResourceDesc *resDesc,
                                                     uint32_t importGemName, uint32_t *outGemName,
                                                     uint32_t *outRowPitch, uint64_t *outTotalSize,
                                                     uint32_t *outBoOffset);
void                A650Vkd3dResDestroy(A650Vkd3dResource *res);
uint64_t            A650Vkd3dResGetGpuVa(A650Vkd3dResource *res);
void               *A650Vkd3dResGetCpuPtr(A650Vkd3dResource *res);
int                 A650Vkd3dResMap(A650Vkd3dResource *res, uint32_t subresource, void **outPtr);
void                A650Vkd3dResUnmap(A650Vkd3dResource *res, uint32_t subresource);
void               *A650Vkd3dResAcquireCpuPtr(A650Vkd3dResource *res);
int                 A650Vkd3dResGetSubresourceLayout(A650Vkd3dResource *res, uint32_t subresource,
                                                     uint64_t *outOffset, uint32_t *outRowPitch,
                                                     uint32_t *outDepthPitch);
int                 A650Vkd3dResFlushCpuWrites(A650Vkd3dResource *res);
void                A650Vkd3dResGetMipPacking(A650Vkd3dDevice *dev, A650Vkd3dResource *res,
                                              uint32_t *outNumPackedMips,
                                              uint32_t *outNumTilesForPackedMips);

typedef struct A650D12PresentDiag {
    uint32_t curLayout;
    uint32_t restoreLayout;
    uint32_t vkFmt;
    int32_t  submitVr;
    int32_t  waitVr;
    uint32_t sampledCount;
    uint32_t nonZeroRgbCount;
    uint32_t px[4]; /* TL, center, Q1, Q3 */
} A650D12PresentDiag;

/* Zero-copy WDDM Primary BO staging buffer allocated on vkd3d's VkDevice (for TOPAZGPU_NR_GEM_BY_IOVA) */
int                 A650Vkd3dResAttachPrimaryScanout(A650Vkd3dDevice *dev, A650Vkd3dResource *res,
                                                     uint32_t width, uint32_t height, uint32_t pitch,
                                                     uint64_t totalBytes, uint64_t *outGpuIova, void **outCpuPtr);
int                 A650Vkd3dPresentZeroCopy(A650Vkd3dDevice *dev, A650Vkd3dQueue *q, A650Vkd3dResource *src,
                                             A650D12PresentDiag *outDiag);

/* Descriptor heaps (1:1 pass-through!) */
uint32_t            A650Vkd3dGetDescIncrement(A650Vkd3dDevice *dev, uint32_t type);
A650Vkd3dDescHeap  *A650Vkd3dDescHeapCreate(A650Vkd3dDevice *dev, uint32_t type, uint32_t numDescs,
                                           uint32_t shaderVisible, uint64_t *outCpuStart, uint64_t *outGpuStart);
void                A650Vkd3dDescHeapDestroy(A650Vkd3dDescHeap *dh);
void                A650Vkd3dCreateCbv(A650Vkd3dDevice *dev, uint64_t gpuVa, uint32_t sizeBytes, uint64_t dstCpu);
void                A650Vkd3dCreateSrv(A650Vkd3dDevice *dev, A650Vkd3dResource *res, const A650D12SrvDesc *desc, uint64_t dstCpu);
void                A650Vkd3dCreateUav(A650Vkd3dDevice *dev, A650Vkd3dResource *res, const A650D12UavDesc *desc, uint64_t dstCpu);
void                A650Vkd3dCreateRtv(A650Vkd3dDevice *dev, A650Vkd3dResource *res, const A650D12RtvDesc *desc, uint64_t dstCpu);
void                A650Vkd3dCreateDsv(A650Vkd3dDevice *dev, A650Vkd3dResource *res, const A650D12DsvDesc *desc, uint64_t dstCpu);
void                A650Vkd3dCreateSampler(A650Vkd3dDevice *dev, const A650D12SamplerDesc *desc, uint64_t dstCpu);
void                A650Vkd3dCreateSampler2(A650Vkd3dDevice *dev, const A650D12SamplerDesc2 *desc, uint64_t dstCpu);
void                A650Vkd3dCopyDescriptors(A650Vkd3dDevice *dev,
                                             uint32_t numDst, const uint64_t *dstStarts, const uint32_t *dstSizes,
                                             uint32_t numSrc, const uint64_t *srcStarts, const uint32_t *srcSizes,
                                             uint32_t heapType);
void                A650Vkd3dCopyDescriptorsSimple(A650Vkd3dDevice *dev, uint32_t count,
                                                   uint64_t dstStart, uint64_t srcStart, uint32_t heapType);

/* Root signatures, PSOs, query heaps, command signatures */
A650Vkd3dRootSig   *A650Vkd3dRootSigCreate(A650Vkd3dDevice *dev, const A650D12RootSigDesc *desc);
void                A650Vkd3dRootSigDestroy(A650Vkd3dRootSig *rs);
A650Vkd3dPso       *A650Vkd3dGraphicsPsoCreate(A650Vkd3dDevice *dev, const A650D12GraphicsPsoDesc *desc);
A650Vkd3dPso       *A650Vkd3dComputePsoCreate(A650Vkd3dDevice *dev, A650Vkd3dRootSig *rs, A650D12ShaderBytecode cs);
void                A650Vkd3dPsoDestroy(A650Vkd3dPso *pso);

A650Vkd3dPipeLib   *A650Vkd3dPipeLibCreate(A650Vkd3dDevice *dev, const void *blob, size_t blobSize, int32_t *outHr);
void                A650Vkd3dPipeLibDestroy(A650Vkd3dPipeLib *lib);
int32_t             A650Vkd3dPipeLibStore(A650Vkd3dPipeLib *lib, const uint16_t *nameUtf16, A650Vkd3dPso *pso);
size_t              A650Vkd3dPipeLibGetSerializedSize(A650Vkd3dPipeLib *lib);
int32_t             A650Vkd3dPipeLibSerialize(A650Vkd3dPipeLib *lib, void *outBuf, size_t bufSize);
A650Vkd3dPso       *A650Vkd3dPipeLibLoadGraphicsPso(A650Vkd3dDevice *dev, A650Vkd3dPipeLib *lib,
                                                    const uint16_t *nameUtf16, const A650D12GraphicsPsoDesc *desc,
                                                    int32_t *outHr);
A650Vkd3dPso       *A650Vkd3dPipeLibLoadComputePso(A650Vkd3dDevice *dev, A650Vkd3dPipeLib *lib,
                                                   const uint16_t *nameUtf16, A650Vkd3dRootSig *rs,
                                                   A650D12ShaderBytecode cs, int32_t *outHr);

A650Vkd3dQueryHeap *A650Vkd3dQueryHeapCreate(A650Vkd3dDevice *dev, uint32_t type, uint32_t count);
void                A650Vkd3dQueryHeapDestroy(A650Vkd3dQueryHeap *qh);
A650Vkd3dCmdSig    *A650Vkd3dCmdSigCreate(A650Vkd3dDevice *dev, uint32_t byteStride, uint32_t numArgs,
                                          const A650D12IndirectArgDesc *args, A650Vkd3dRootSig *rs);
void                A650Vkd3dCmdSigDestroy(A650Vkd3dCmdSig *cs);

/* Command list recording */
void A650Vkd3dCmdDraw(A650Vkd3dCmdList *cl, uint32_t vtxCnt, uint32_t instCnt, uint32_t startVtx, uint32_t startInst);
void A650Vkd3dCmdDrawIndexed(A650Vkd3dCmdList *cl, uint32_t idxCnt, uint32_t instCnt, uint32_t startIdx, int32_t baseVtx, uint32_t startInst);
void A650Vkd3dCmdDispatch(A650Vkd3dCmdList *cl, uint32_t gx, uint32_t gy, uint32_t gz);
void A650Vkd3dCmdCopyBufferRegion(A650Vkd3dCmdList *cl, A650Vkd3dResource *dst, uint64_t dstOff,
                                  A650Vkd3dResource *src, uint64_t srcOff, uint64_t numBytes);
void A650Vkd3dCmdCopyTextureRegion(A650Vkd3dCmdList *cl, const A650D12TexCopyLoc *dst, uint32_t dx, uint32_t dy, uint32_t dz,
                                   const A650D12TexCopyLoc *src, const A650D12Box *srcBox);
void A650Vkd3dCmdCopyResource(A650Vkd3dCmdList *cl, A650Vkd3dResource *dst, A650Vkd3dResource *src);
void A650Vkd3dCmdCopyTiles(A650Vkd3dCmdList *cl, A650Vkd3dResource *tiledRes, const A650D12TileCoord *coord,
                           const A650D12TileRegionSize *size, A650Vkd3dResource *buf, uint64_t bufOff, uint32_t flags);
void A650Vkd3dCmdResolveSubresource(A650Vkd3dCmdList *cl, A650Vkd3dResource *dst, uint32_t dstSub,
                                    A650Vkd3dResource *src, uint32_t srcSub, uint32_t format);
void A650Vkd3dCmdResolveSubresourceRegion(A650Vkd3dCmdList *cl, A650Vkd3dResource *dst, uint32_t dstSub,
                                          uint32_t dstX, uint32_t dstY, A650Vkd3dResource *src, uint32_t srcSub,
                                          const A650D12Rect *srcRect, uint32_t format, uint32_t mode);
void A650Vkd3dCmdClearRtv(A650Vkd3dCmdList *cl, uint64_t rtvCpu, const float color[4], uint32_t numRects, const A650D12Rect *rects);
void A650Vkd3dCmdClearDsv(A650Vkd3dCmdList *cl, uint64_t dsvCpu, uint32_t clearFlags, float depth, uint8_t stencil,
                          uint32_t numRects, const A650D12Rect *rects);
void A650Vkd3dCmdClearUavUint(A650Vkd3dCmdList *cl, uint64_t gpuH, uint64_t cpuH, A650Vkd3dResource *res,
                              const uint32_t vals[4], uint32_t numRects, const A650D12Rect *rects);
void A650Vkd3dCmdClearUavFloat(A650Vkd3dCmdList *cl, uint64_t gpuH, uint64_t cpuH, A650Vkd3dResource *res,
                               const float vals[4], uint32_t numRects, const A650D12Rect *rects);
void A650Vkd3dCmdDiscardResource(A650Vkd3dCmdList *cl, A650Vkd3dResource *res, uint32_t numRects, const A650D12Rect *rects,
                                 uint32_t firstSub, uint32_t numSubs, int hasRegion);
void A650Vkd3dCmdResourceBarrier(A650Vkd3dCmdList *cl, uint32_t count, const A650D12Barrier *barriers);
void A650Vkd3dCmdExecuteBundle(A650Vkd3dCmdList *cl, A650Vkd3dCmdList *bundle);
void A650Vkd3dCmdExecuteIndirect(A650Vkd3dCmdList *cl, A650Vkd3dCmdSig *sig, uint32_t maxCount,
                                 A650Vkd3dResource *argBuf, uint64_t argOff,
                                 A650Vkd3dResource *cntBuf, uint64_t cntOff);
void A650Vkd3dCmdBeginQuery(A650Vkd3dCmdList *cl, A650Vkd3dQueryHeap *qh, uint32_t type, uint32_t idx);
void A650Vkd3dCmdEndQuery(A650Vkd3dCmdList *cl, A650Vkd3dQueryHeap *qh, uint32_t type, uint32_t idx);
void A650Vkd3dCmdResolveQueryData(A650Vkd3dCmdList *cl, A650Vkd3dQueryHeap *qh, uint32_t type,
                                  uint32_t startIdx, uint32_t numQueries, A650Vkd3dResource *dst, uint64_t dstOff);
void A650Vkd3dCmdSetPredication(A650Vkd3dCmdList *cl, A650Vkd3dResource *buf, uint64_t offset, uint32_t op);
void A650Vkd3dCmdSetTopology(A650Vkd3dCmdList *cl, uint32_t topo);
void A650Vkd3dCmdSetViewports(A650Vkd3dCmdList *cl, uint32_t count, const A650D12Viewport *vps);
void A650Vkd3dCmdSetScissors(A650Vkd3dCmdList *cl, uint32_t count, const A650D12Rect *rects);
void A650Vkd3dCmdSetBlendFactor(A650Vkd3dCmdList *cl, const float factor[4]);
void A650Vkd3dCmdSetStencilRef(A650Vkd3dCmdList *cl, uint32_t ref);
void A650Vkd3dCmdSetFrontAndBackStencilRef(A650Vkd3dCmdList *cl, uint32_t frontRef, uint32_t backRef);
void A650Vkd3dCmdSetDepthBounds(A650Vkd3dCmdList *cl, float minD, float maxD);
void A650Vkd3dCmdSetSamplePositions(A650Vkd3dCmdList *cl, uint32_t numSamples, uint32_t numPixels, const int8_t *xyPairs);
void A650Vkd3dCmdSetViewInstanceMask(A650Vkd3dCmdList *cl, uint32_t mask);
void A650Vkd3dCmdWriteBufferImmediate(A650Vkd3dCmdList *cl, uint32_t count, const uint64_t *dests, const uint32_t *vals, const uint32_t *modes);
void A650Vkd3dCmdSetPso(A650Vkd3dCmdList *cl, A650Vkd3dPso *pso);
void A650Vkd3dCmdSetDescriptorHeaps(A650Vkd3dCmdList *cl, uint32_t count, A650Vkd3dDescHeap **heaps);
void A650Vkd3dCmdSetRootSig(A650Vkd3dCmdList *cl, int isCompute, A650Vkd3dRootSig *rs);
void A650Vkd3dCmdSetRootDescTable(A650Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint64_t gpuHandle);
void A650Vkd3dCmdSetRoot32BitConst(A650Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint32_t val, uint32_t off);
void A650Vkd3dCmdSetRoot32BitConsts(A650Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint32_t num, const void *data, uint32_t off);
void A650Vkd3dCmdSetRootCbv(A650Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint64_t va);
void A650Vkd3dCmdSetRootSrv(A650Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint64_t va);
void A650Vkd3dCmdSetRootUav(A650Vkd3dCmdList *cl, int isCompute, uint32_t idx, uint64_t va);
void A650Vkd3dCmdSetIndexBuffer(A650Vkd3dCmdList *cl, uint64_t va, uint32_t sizeBytes, uint32_t format, int valid);
void A650Vkd3dCmdSetVertexBuffers(A650Vkd3dCmdList *cl, uint32_t startSlot, uint32_t numViews, const A650D12VertexBufferView *views);
void A650Vkd3dCmdSetSoTargets(A650Vkd3dCmdList *cl, uint32_t startSlot, uint32_t numViews, const A650D12StreamOutputView *views);
void A650Vkd3dCmdSetRenderTargets(A650Vkd3dCmdList *cl, uint32_t numRtv, const uint64_t *rtvCpu, int singleHandle, uint64_t dsvCpu, int hasDsv);
void A650Vkd3dCmdClearRootArguments(A650Vkd3dCmdList *cl);

/* Diagnostic error queries (non-invasive) */
int32_t A650Vkd3dGetLastError(char *outBuf, size_t bufCap);
int32_t A650Vkd3dGetDeviceRemovedReason(A650Vkd3dDevice *dev);

#ifdef __cplusplus
}
#endif

#endif /* A650_D12_VKD3D_H */
