#pragma once
using Meta = D3D12DDI_HMETACOMMAND_0052;
using Stage = D3D12DDI_META_COMMAND_PARAMETER_STAGE;
struct Kernel {
    HvxDevice *dev;
    Plan plan;
    UINT inputs, outputs;
};
struct Op {
    GUID id;
    const wchar_t *name;
    Function fn;
    UINT words, inputs, tail = 0, outputs = 1;
};
static const Op ops[] = {
    {MatMulId, L"HVX GEMM", Function::Gemm, 89, 3},
    {{0x17804d6b, 0xebfe, 0x426f, {0x88, 0xfc, 0xfe, 0xa7, 0x2e, 0x3f, 0x33, 0x56}},
     L"HVX Convolution",
     Function::Convolution,
     107,
     3},
    {{0xb145b72d, 0x5da6, 0x4a0c, {0xb7, 0x8f, 0x0f, 0xd2, 0x10, 0xe0, 0x35, 0xc8}},
     L"HVX Reduce",
     Function::Reduce,
     44,
     1},
    {{0xfaf24e4f, 0xc6d0, 0x418f, {0xae, 0xe1, 0x3d, 0xae, 0xc7, 0xb6, 0x29, 0x1b}},
     L"HVX Pooling",
     Function::Pool,
     56,
     1},
    {{0x98460d89, 0x6d1c, 0x45a1, {0x9e, 0x54, 0x48, 0x4a, 0x82, 0x54, 0x45, 0x3e}},
     L"HVX Mvn",
     Function::Mvn,
     90,
     3,
     4,
     1},
    {{0xe7ab4322, 0xd08d, 0x4683, {0xb6, 0x9a, 0xc6, 0xa4, 0xfb, 0x41, 0x0f, 0x6d}},
     L"HVX Batch",
     Function::Batch,
     127,
     5,
     4,
     1},
    {{0x66afd7b3, 0xf7b9, 0x4e76, {0xac, 0xa3, 0x52, 0x6d, 0xf0, 0x3c, 0xf0, 0x7f}},
     L"HVX Rnn",
     Function::Rnn,
     172,
     6,
     0,
     2},
    {{0xbe5a62b8, 0x0128, 0x43c4, {0xbc, 0xa0, 0xec, 0x05, 0xbc, 0x7c, 0xdc, 0x01}},
     L"HVX Gru",
     Function::Gru,
     177,
     6,
     0,
     2},
    {{0xdc6d11d0, 0x1264, 0x4de4, {0xb6, 0x38, 0xb5, 0xbc, 0x22, 0xfc, 0x36, 0x1d}},
     L"HVX Lstm",
     Function::Lstm,
     245,
     8,
     4,
     3},
    {{0x9aed688e, 0x7405, 0x45e3, {0x8e, 0xaf, 0x1c, 0x43, 0x59, 0xad, 0x90, 0x36}},
     L"HVX Roi",
     Function::Roi,
     65,
     2,
     4,
     1},
    {{0xac34b667, 0xc0e4, 0x4371, {0xaf, 0x55, 0x63, 0x0a, 0x7c, 0xf1, 0x98, 0xd9}},
     L"HVX Attn",
     Function::Attn,
     320,
     12,
     0,
     3},
};
static const Op *FindOp(GUID id) {
    for (auto &op : ops)
        if (op.id == id)
            return &op;
    return nullptr;
}
static void MetaFunctions(D3D12DDI_DEVICE_FUNCS_CORE_0102 *t) {
    t->pfnEnumerateMetaCommands = [](HD, UINT *n, D3D12DDIARG_META_COMMAND_DESC *desc) -> HRESULT {
        if (!n || (desc && *n < _countof(ops)))
            return E_INVALIDARG;
        if (desc)
            for (UINT i = 0; i < _countof(ops); i++)
                desc[i] = {ops[i].id, ops[i].name, D3D12DDI_GRAPHICS_STATE_NONE, D3D12DDI_GRAPHICS_STATE_NONE};
        *n = _countof(ops);
        return S_OK;
    };
    t->pfnEnumerateMetaCommandParameters = [](HD, GUID id, Stage stage, UINT *n,
                                              D3D12DDIARG_META_COMMAND_PARAMETER_DESC *out) -> HRESULT {
        auto op = FindOp(id);
        if (!op || !n || (UINT)stage > 2)
            return E_INVALIDARG;
        UINT count = stage == 0 ? op->words + !!op->tail : op->inputs + 2 + (stage == 2 ? op->outputs : 0);
        if (out && *n < count)
            return E_INVALIDARG;

        if (out)
            for (UINT i = 0; i < count; ++i) {
                out[i] = {stage ? (i < op->inputs   ? L"Input"
                                   : i < count - 2  ? L"Output"
                                   : i == count - 2 ? L"Temporary"
                                                    : L"Persistent")
                                : L"Tensor field",
                          stage ? D3D12DDI_META_COMMAND_PARAMETER_TYPE_GPU_DESCRIPTOR_HANDLE_HEAP_TYPE_CBV_SRV_UAV
                                : (i == op->words ? D3D12DDI_META_COMMAND_PARAMETER_TYPE_FLOAT
                                                  : D3D12DDI_META_COMMAND_PARAMETER_TYPE_UINT64),
                          (stage == 2 && i >= op->inputs && i < op->inputs + op->outputs)
                              ? D3D12DDI_META_COMMAND_PARAMETER_FLAG_OUTPUT
                              : D3D12DDI_META_COMMAND_PARAMETER_FLAG_INPUT,
                          stage ? D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS : D3D12DDI_RESOURCE_STATE_COMMON};
            }
        *n = count;
        return S_OK;
    };
    t->pfnCalcPrivateMetaCommandSize = [](HD, GUID, UINT, const void *, SIZE_T) { return sizeof(Kernel); };
    t->pfnCreateMetaCommand = [](HD d, GUID id, UINT mask, const void *data, SIZE_T bytes, Meta h,
                                 D3D12DDI_HRTMETACOMMAND_0052) -> HRESULT {
        auto op = FindOp(id);
        Plan p = {};
        Trace("create op", id.Data1, bytes);
        // Packed creation records may end in a 32-bit field or be unaligned.
        UINT64 aligned[320]{};
        if (!op || mask > 1 || !data || bytes != 8 * op->words + op->tail || bytes > sizeof aligned)
            return DXGI_ERROR_UNSUPPORTED;
        memcpy(aligned, data, bytes);
        if (!p.Parse(op->fn, aligned))
            return DXGI_ERROR_UNSUPPORTED;
        new (h.pDrvPrivate) Kernel{Dev(d), p, op->inputs, op->outputs};
        return S_OK;
    };
    t->pfnDestroyMetaCommand = [](HD, Meta h) { ((Kernel *)h.pDrvPrivate)->~Kernel(); };
    t->pfnGetMetaCommandRequiredParameterInfo = [](Meta, Stage stage, UINT i,
                                                   D3D12DDIARG_META_COMMAND_REQUIRED_PARAMETER_INFO *out) {
        out->ResourceSize = 0;
    }; // No temporary or persistent storage.
}
static bool BindTensor(List *list, UINT64 address, UINT index, Command &cmd) {
    const UINT sizes[] = {4 * cmd.plan.a.extent, 4 * cmd.plan.b.extent, 4 * cmd.plan.y.extent, 4 * cmd.plan.c.extent};
    bool native = cmd.packet.op == HvxVector;
    if (index >= (native ? _countof(cmd.plan.native.io) : _countof(sizes)))
        return false;
    UINT bytes = native ? 4 * cmd.plan.native.io[index].extent : sizes[index];
    for (auto h : list->heaps) {
        auto v = (Views *)h.pDrvPrivate;
        if (!v || v->type != D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
            continue;
        UINT64 off = address - (UINT64)v->base;
        if (off % sizeof(View) || off / sizeof(View) >= v->count)
            continue;
        auto &u = v->base[off / sizeof(View)].uav;
        if (u.ResourceDimension != D3D12DDI_RT_BUFFER || u.Format != DXGI_FORMAT_UNKNOWN ||
            u.Buffer.StructureByteStride != 4 || u.Buffer.FirstElement > HvxLimit / 4 ||
            u.Buffer.NumElements < bytes / 4 || u.Buffer.hDrvCounterResource.pDrvPrivate)
            return false;
        UINT start = (UINT)u.Buffer.FirstElement * 4;
        for (auto b = list->dev->buffers; b; b = b->next) {
            if (b != u.hDrvResource.pDrvPrivate)
                continue;
            if (start > b->width || bytes > b->width - start)
                return false;
            cmd.handles[index] = b->heap->allocation;
            (native ? cmd.offsets[index] : cmd.packet.offset[index]) = (UINT)b->offset + start;
            return true;
        }
    }
    return false;
}
static void MetaList(D3D12DDI_COMMAND_LIST_FUNCS_3D_0099 *l) {
    l->pfnInitializeMetaCommand = [](HL h, Meta k, const void *data, SIZE_T size) {
        auto list = (List *)h.pDrvPrivate;
        auto kernel = (Kernel *)k.pDrvPrivate;
        const UINT64 empty[14] = {};
        Trace("init op", (UINT)kernel->plan.fn, size);
        if (list->closed || kernel->dev != list->dev || !data || size != 8 * (kernel->inputs + 2) ||
            memcmp(data, empty, size))
            list->Error(E_INVALIDARG);
    };
    l->pfnExecuteMetaCommand = [](HL h, Meta k, const void *data, SIZE_T size) {
        auto list = (List *)h.pDrvPrivate;
        auto kernel = (Kernel *)k.pDrvPrivate;
        auto args = (const UINT64 *)data;
        const auto &p = kernel->plan;
        UINT out = p.b.extent ? 3 : 1;
        Trace("execute op", (UINT)p.fn, size);
        if (p.fn >= Function::Mvn) {
            auto &v = p.native;
            UINT count = kernel->inputs + kernel->outputs + 2;
            if (list->closed || kernel->dev != list->dev || !args || size != count * 8) {
                list->Error(E_INVALIDARG);
                return;
            }
            Command cmd = {{HvxVector}};
            cmd.plan = p;
            bool ok = true;
            AcquireSRWLockShared(&list->dev->guard);
            for (UINT i = 0; i < count && ok; i++) {
                if (i < v.inputs || i == v.outputSlot)
                    ok = args[i] && BindTensor(list, args[i], i == v.outputSlot ? v.inputs : i, cmd);
                else
                    ok = !args[i];
            }
            ReleaseSRWLockShared(&list->dev->guard);
            for (UINT i = 0; i < v.inputs; i++)
                if (cmd.handles[i] == cmd.handles[v.inputs])
                    ok = false;
            if (!ok) {
                list->Error(E_INVALIDARG);
                return;
            }
            list->Record(cmd);
            return;
        }
        if (list->closed || kernel->dev != list->dev || !args || size != (out + 3) * 8 || args[out + 1] ||
            args[out + 2] || (out == 3 && bool(args[2]) != bool(p.c.extent))) {
            list->Error(E_INVALIDARG);
            return;
        }
        Command cmd = {{HvxMatMul}};
        cmd.plan = p;
        AcquireSRWLockShared(&list->dev->guard);
        bool ok = BindTensor(list, args[0], 0, cmd) && (!p.b.extent || BindTensor(list, args[1], 1, cmd)) &&
                  (!p.c.extent || BindTensor(list, args[2], 3, cmd)) && BindTensor(list, args[out], 2, cmd);
        ReleaseSRWLockShared(&list->dev->guard);
        if (!ok || cmd.handles[2] == cmd.handles[0] || cmd.handles[2] == cmd.handles[1] ||
            cmd.handles[2] == cmd.handles[3]) {
            list->Error(E_INVALIDARG);
            return;
        }
        list->Record(cmd);
    };
}
