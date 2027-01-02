#pragma once
#ifndef DML_TARGET_VERSION
#define DML_TARGET_VERSION_USE_LATEST
#endif
#include <d3d12.h>
#include <directml.h>
#include <wrl/client.h>
#include <vector>
#include <span>
// SDK-only initializer, recorder, and readback shared with the native sample.
namespace elish {
using Microsoft::WRL::ComPtr;
struct Buffer {
    void *data;
    UINT64 bytes;
    bool owned = false;
};
inline HRESULT ExecuteCompiled(ID3D12Device *d, IDMLDevice *ml, IDMLCompiledOperator *compiled, DML_OPERATOR_TYPE type,
                               std::span<const Buffer> inputs, std::span<const Buffer> outputs) {
    // Binding tables require one entry per schema slot, including trailing
    // absent tensors. DML_BINDING_TYPE_NONE represents each empty slot.
    std::vector<Buffer> paddedIn, paddedOut;
    auto pad = [&](size_t ni, size_t no) {
        if (inputs.size() < ni) {
            paddedIn.assign(inputs.begin(), inputs.end());
            paddedIn.resize(ni);
            inputs = paddedIn;
        }
        if (outputs.size() < no) {
            paddedOut.assign(outputs.begin(), outputs.end());
            paddedOut.resize(no);
            outputs = paddedOut;
        }
    };
    switch (type) {
    case DML_OPERATOR_GRU:
    case DML_OPERATOR_RNN:
        pad(6, 2);
        break;
    case DML_OPERATOR_LSTM:
        pad(8, 3);
        break;
    case DML_OPERATOR_MULTIHEAD_ATTENTION:
        pad(11, 3);
        break;
    case DML_OPERATOR_MULTIHEAD_ATTENTION1:
        pad(12, 3);
        break;
    default:
        break;
    }
    HRESULT hr;
    IDMLCompiledOperator *array[] = {compiled};
    ComPtr<IDMLOperatorInitializer> init;
    if (FAILED(hr = ml->CreateOperatorInitializer(1, array, IID_PPV_ARGS(&init))))
        return hr;
    ComPtr<IDMLCommandRecorder> recorder;
    if (FAILED(hr = ml->CreateCommandRecorder(IID_PPV_ARGS(&recorder))))
        return hr;
    D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_COMPUTE};
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12Fence> fence;
    if (FAILED(hr = d->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) ||
        FAILED(hr = d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))) ||
        FAILED(hr = d->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&allocator))) ||
        FAILED(hr = d->CreateCommandList(0, qd.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list))))
        return hr;
    auto submit = [&](UINT stage) -> HRESULT {
        HRESULT result = list->Close();
        if (FAILED(result))
            return result;
        ID3D12CommandList *lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        if (FAILED(result = queue->Signal(fence.Get(), stage)))
            return result;
        if (FAILED(result = fence->SetEventOnCompletion(stage, nullptr)))
            return result;
        return d->GetDeviceRemovedReason();
    };
    using Resource = ComPtr<ID3D12Resource>;
    auto allocate = [&](Resource &res, D3D12_HEAP_TYPE type, UINT64 bytes) -> HRESULT {
        D3D12_HEAP_PROPERTIES hp = {type};
        D3D12_RESOURCE_DESC r = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                 D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        if (type == D3D12_HEAP_TYPE_DEFAULT)
            r.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        auto state = type == D3D12_HEAP_TYPE_UPLOAD     ? D3D12_RESOURCE_STATE_GENERIC_READ
                     : type == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST
                                                        : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        return d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &r, state, nullptr, IID_PPV_ARGS(&res));
    };
    auto transition = [&](ID3D12Resource *res, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = {res, 0, from, to};
        list->ResourceBarrier(1, &b);
    };
    size_t count = inputs.size() + outputs.size();
    std::vector<Resource> gpu(count), host(count);
    std::vector<DML_BUFFER_BINDING> buffers(count), constants(inputs.size());
    std::vector<DML_BINDING_DESC> bindings(count);
    bool owned = false;
    for (size_t i = 0; i < count; i++) {
        bool in = i < inputs.size();
        auto &buf = in ? inputs[i] : outputs[i - inputs.size()];
        if (!buf.bytes && !buf.data)
            continue;
        if (!buf.bytes || !buf.data || buf.bytes % 4 || (!in && buf.owned))
            return E_INVALIDARG;
        if (FAILED(hr = allocate(gpu[i], D3D12_HEAP_TYPE_DEFAULT, buf.bytes)) ||
            FAILED(hr = allocate(host[i], in ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_READBACK, buf.bytes)))
            return hr;
        if (in) {
            void *ptr;
            if (FAILED(hr = host[i]->Map(0, nullptr, &ptr)))
                return hr;
            memcpy(ptr, buf.data, buf.bytes);
            host[i]->Unmap(0, nullptr);
            transition(gpu[i].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyBufferRegion(gpu[i].Get(), 0, host[i].Get(), 0, buf.bytes);
            transition(gpu[i].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        buffers[i] = {gpu[i].Get(), 0, buf.bytes};
        if (buf.owned) {
            constants[i] = buffers[i];
            owned = true;
        } else
            bindings[i] = {DML_BINDING_TYPE_BUFFER, &buffers[i]};
    }
    auto ip = init->GetBindingProperties(), ep = compiled->GetBindingProperties();
    UINT descriptors = max(1u, max(ip.RequiredDescriptorCount, ep.RequiredDescriptorCount));
    UINT64 tmp = max(ip.TemporaryResourceSize, ep.TemporaryResourceSize);
    Resource scratch, persistent;
    if (tmp && FAILED(hr = allocate(scratch, D3D12_HEAP_TYPE_DEFAULT, tmp)))
        return hr;
    if (ep.PersistentResourceSize &&
        FAILED(hr = allocate(persistent, D3D12_HEAP_TYPE_DEFAULT, ep.PersistentResourceSize)))
        return hr;
    DML_BUFFER_BINDING sb = {scratch.Get(), 0, tmp}, pb = {persistent.Get(), 0, ep.PersistentResourceSize};
    DML_BINDING_DESC temp = {DML_BINDING_TYPE_BUFFER, &sb}, persist = {DML_BINDING_TYPE_BUFFER, &pb};
    D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, descriptors,
                                     D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    ComPtr<ID3D12DescriptorHeap> heap;
    if (FAILED(hr = d->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))))
        return hr;
    for (UINT stage = 0; stage < 2; stage++) {
        auto ptr = heap.Get();
        list->SetDescriptorHeaps(1, &ptr);
        ComPtr<IDMLBindingTable> table;
        IDMLDispatchable *target = stage ? static_cast<IDMLDispatchable *>(compiled) : init.Get();
        DML_BINDING_TABLE_DESC td = {target, heap->GetCPUDescriptorHandleForHeapStart(),
                                     heap->GetGPUDescriptorHandleForHeapStart(), descriptors};

        if (FAILED(hr = ml->CreateBindingTable(&td, IID_PPV_ARGS(&table))))
            return hr;
        if (target->GetBindingProperties().TemporaryResourceSize)
            table->BindTemporaryResource(&temp);
        if (stage) {
            if (persistent)
                table->BindPersistentResource(&persist);
            if (!inputs.empty())
                table->BindInputs((UINT)inputs.size(), bindings.data());
            table->BindOutputs((UINT)outputs.size(), bindings.data() + inputs.size());
        } else {
            if (owned) {
                DML_BUFFER_ARRAY_BINDING arr = {(UINT)constants.size(), constants.data()};
                DML_BINDING_DESC input = {DML_BINDING_TYPE_BUFFER_ARRAY, &arr};
                table->BindInputs(1, &input);
            }
            if (persistent)
                table->BindOutputs(1, &persist);
        }
        recorder->RecordDispatch(list.Get(), target, table.Get());
        if (FAILED(hr = ml->GetDeviceRemovedReason()))
            return hr;
        if (stage)
            for (size_t i = inputs.size(); i < count; i++)
                if (gpu[i]) {
                    transition(gpu[i].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
                    list->CopyBufferRegion(host[i].Get(), 0, gpu[i].Get(), 0, buffers[i].SizeInBytes);
                }
        if (FAILED(hr = submit(stage + 1)))
            return hr;
        if (!stage && (FAILED(hr = allocator->Reset()) || FAILED(hr = list->Reset(allocator.Get(), nullptr))))
            return hr;
    }
    for (size_t i = inputs.size(); i < count; i++)
        if (host[i]) {
            void *ptr;
            if (FAILED(hr = host[i]->Map(0, nullptr, &ptr)))
                return hr;
            memcpy(outputs[i - inputs.size()].data, ptr, buffers[i].SizeInBytes);
            host[i]->Unmap(0, nullptr);
        }
    return S_OK;
}

} // namespace elish
