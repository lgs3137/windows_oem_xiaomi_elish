#pragma once
#include <winternl.h>
#include <d3dkmthk.h>
#include <memory>
#include <span>
#include "mcdm/buffers.h"
#include "skel/vector_abi.h"

namespace elish {
// Physical WDDM queue for the extension operators. Never open the default
// adapter. Match the DML parent LUID and Elish KMD ABI before submitting.
class VectorQueue {
    D3DKMT_OPENADAPTERFROMLUID adapter{};
    D3DKMT_CREATEDEVICE device{};
    D3DKMT_CREATECONTEXT context{};
    UINT serial = 0;
    std::unique_ptr<HvxReply> reply;

  public:
    VectorQueue() = default;
    VectorQueue(const VectorQueue &) = delete;
    VectorQueue &operator=(const VectorQueue &) = delete;
    ~VectorQueue() {
        if (context.hContext) {
            D3DKMT_DESTROYCONTEXT c = {context.hContext};
            D3DKMTDestroyContext(&c);
        }
        if (device.hDevice) {
            D3DKMT_DESTROYDEVICE d = {device.hDevice};
            D3DKMTDestroyDevice(&d);
        }
        if (adapter.hAdapter) {
            D3DKMT_CLOSEADAPTER a = {adapter.hAdapter};
            D3DKMTCloseAdapter(&a);
        }
    }
    HRESULT Open(LUID id) {
        adapter.AdapterLuid = id;
        NTSTATUS s = D3DKMTOpenAdapterFromLuid(&adapter);
        if (s < 0)
            return HRESULT_FROM_NT(s);
        HvxMemory info = {};
        D3DKMT_QUERYADAPTERINFO query = {adapter.hAdapter, KMTQAITYPE_UMDRIVERPRIVATE, &info, sizeof info};
        if (D3DKMTQueryAdapterInfo(&query) < 0 || info.abi != 0x69800001 || info.vectorOps != V_LIMIT - 1)
            return DXGI_ERROR_UNSUPPORTED;
        device.hAdapter = adapter.hAdapter;
        s = D3DKMTCreateDevice(&device);
        if (s < 0)
            return HRESULT_FROM_NT(s);
        context.hDevice = device.hDevice;
        context.EngineAffinity = 1;
        s = D3DKMTCreateContext(&context);
        if (s < 0)
            return HRESULT_FROM_NT(s);
        reply.reset(new (std::nothrow) HvxReply{});
        return reply ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT Execute(ELISH_VECTOR_CONFIG cfg, const float *a, const float *b, std::span<float> out) {
        if (!ElishValidVector(&cfg) || !context.pCommandBuffer || context.CommandBufferSize < sizeof(HvxDma))
            return E_INVALIDARG;
        // The wire reply is always a full tile. Row reductions only produce
        // one value per group, even when a command spans several rows.
        const UINT produced = cfg.fn >= V_ROW_DOT && cfg.fn <= V_ROW_INT_DOT ? cfg.count / cfg.group : cfg.count;
        if (out.size() != produced)
            return E_INVALIDARG;
        auto dma = static_cast<HvxDma *>(context.pCommandBuffer);
        dma->tag = HvxAllocTag;
        dma->op = HvxVector;
        dma->serial = ++serial;
        auto tile = reinterpret_cast<ELISH_VECTOR_INPUT *>(dma->data);
        *tile = {};
        tile->config = cfg;
        memcpy(tile->values[0], a, 4 * (cfg.fn == V_LOOKUP ? cfg.params[0] : cfg.count));
        if (b)
            memcpy(tile->values[1], b, 4 * cfg.count);
        D3DKMT_RENDER render = {};
        render.hContext = context.hContext;
        render.CommandLength = offsetof(HvxDma, data) + sizeof(*tile);
        NTSTATUS s = D3DKMTRender(&render);
        if (s < 0)
            return HRESULT_FROM_NT(s);
        context.pCommandBuffer = render.pNewCommandBuffer;
        context.CommandBufferSize = render.NewCommandBufferSize;
        D3DKMT_ESCAPE e = {};
        e.hAdapter = adapter.hAdapter;
        e.hDevice = device.hDevice;
        e.hContext = context.hContext;
        e.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
        e.pPrivateDriverData = reply.get();
        e.PrivateDriverDataSize = sizeof(HvxReply);
        reply->tag = HvxAllocTag;
        reply->serial = serial;
        reply->length = 0;
        auto start = GetTickCount64();
        for (UINT attempt = 0;; attempt++) {
            s = D3DKMTEscape(&e);
            if (s < 0)
                return HRESULT_FROM_NT(s);
            if (reply->length)
                break;
            if (GetTickCount64() - start > 5000)
                return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            if (attempt < 32)
                SwitchToThread();
            else
                Sleep(1);
        }
        if (reply->status < 0)
            return HRESULT_FROM_NT(reply->status);
        if (reply->serial != serial || reply->length != sizeof(ELISH_VECTOR_OUTPUT))
            return E_FAIL;
        memcpy(out.data(), reply->data, out.size_bytes());
        return S_OK;
    }
};
} // namespace elish
