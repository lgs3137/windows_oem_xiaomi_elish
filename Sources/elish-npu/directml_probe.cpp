#define DML_TARGET_VERSION_USE_LATEST
#include <vector>
// Enumerate actual D3D12 devices. Never count a GPU as an NPU.
#include <windows.h>
#include <initguid.h>
#include <dxcore.h>
#include <d3d12.h>
#include <directml.h>
#include <wrl/client.h>
#include <cstdio>
#include <winternl.h>
#include <d3dkmthk.h>
#include "mcdm/buffers.h"
#include "elish_ml.h"
#include "directml_cases.h"
struct Sample {
    LONGLONG time=-1;
    UINT64 hz=0,live=0,usage=0,tick=0;
    UINT64 committed=0,resident=0,process=0,limit=0;
    bool valid=false;
    NPU_STATS dsp={};
    bool Holds(const Sample &base,UINT64 bytes)const{
        return valid && base.valid && limit==base.limit && process==base.process+bytes &&
            committed>=bytes && resident>=bytes && resident<=limit;
    }
};
static Sample Snapshot(LUID id,const char *label,const Sample *prev=nullptr){
    Sample s;
    D3DKMT_QUERYSTATISTICS q={};q.AdapterLuid=id;q.Type=D3DKMT_QUERYSTATISTICS_NODE;
    if(D3DKMTQueryStatistics(&q)>=0)s.time=q.QueryResult.NodeInformation.GlobalInformation.RunningTime.QuadPart;
    s.tick=GetTickCount64();
    q={};q.AdapterLuid=id;q.Type=D3DKMT_QUERYSTATISTICS_SEGMENT;
    auto ms=D3DKMTQueryStatistics(&q);auto &seg=q.QueryResult.SegmentInformation;
    // The HVX physical adapter exposes one segment. KMT ordinals start at 0.
    s.committed=seg.BytesCommitted;s.resident=seg.BytesResident;s.limit=seg.CommitLimit;
    D3DKMT_QUERYSTATISTICS proc={};proc.AdapterLuid=id;proc.Type=D3DKMT_QUERYSTATISTICS_PROCESS_SEGMENT;
    proc.hProcess=GetCurrentProcess();
    auto pm=D3DKMTQueryStatistics(&proc);
    s.process=proc.QueryResult.ProcessSegmentInformation.BytesCommitted;
    s.valid=ms>=0 && pm>=0 && s.limit!=0;
    D3DKMT_OPENADAPTERFROMLUID open={id};D3DKMT_NODE_PERFDATA perf={};
    NTSTATUS ps=D3DKMTOpenAdapterFromLuid(&open);
    if(ps>=0){
        D3DKMT_QUERYADAPTERINFO a={open.hAdapter,KMTQAITYPE_NODEPERFDATA,&perf,sizeof(perf)};
        ps=D3DKMTQueryAdapterInfo(&a);if(ps>=0)s.hz=perf.Frequency;
        HvxMemory memory={};a={open.hAdapter,KMTQAITYPE_UMDRIVERPRIVATE,&memory,sizeof(memory)};
        if(D3DKMTQueryAdapterInfo(&a)>=0 && memory.abi==0x69800001)s.live=memory.liveBytes;
        D3DKMT_QUERYVIDEOMEMORYINFO v={};v.hAdapter=open.hAdapter;v.MemorySegmentGroup=D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL;
        if(D3DKMTQueryVideoMemoryInfo(&v)>=0)s.usage=v.CurrentUsage;
        D3DKMT_CLOSEADAPTER close={open.hAdapter};D3DKMTCloseAdapter(&close);
    }
    HANDLE h=CreateFileW(ELISH_CDSP_PATH,GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
    if(h!=INVALID_HANDLE_VALUE){
        DWORD bytes=0;
        if(!DeviceIoControl(h,NPU_IOCTL_STATS,nullptr,0,&s.dsp,sizeof(s.dsp),&bytes,nullptr)||bytes!=sizeof(s.dsp)||s.dsp.Version!=1)s.dsp={};
        CloseHandle(h);
    }
    printf("WDDM %s tick=%llu time100ns=%lld Hz=%llu status=%08lx live=%llu local=%llu segment=%08lx committed=%llu resident=%llu processStatus=%08lx processCommitted=%llu limit=%llu jobs=%llu busy_us=%llu rpc_peak=%llu mapped=%llu reserved=%llu",
        label,s.tick,s.time,s.hz,ps,s.live,s.usage,ms,s.committed,s.resident,pm,s.process,s.limit,s.dsp.Completed,s.dsp.BusyUs,s.dsp.PeakActiveBytes,s.dsp.MappedBytes,s.dsp.ReservedBytes);
    if(prev && s.tick>prev->tick && prev->time>=0 && s.time>=prev->time && s.dsp.TimestampUs>prev->dsp.TimestampUs)
        printf(" engine=%.2f%% vector=%.2f%%",(s.time-prev->time)/(100.*(s.tick-prev->tick)),100.*(s.dsp.BusyUs-prev->dsp.BusyUs)/(s.dsp.TimestampUs-prev->dsp.TimestampUs));
    puts("");return s;
}
using Microsoft::WRL::ComPtr;
static HRESULT CheckObjects(ID3D12Device *d,IDMLDevice *ml,bool compute,UINT duration,const Sample &idle){
    UINT sizes[3][4]={{1,1,64,256},{1,1,256,128},{1,1,64,128}};
    DML_BUFFER_TENSOR_DESC b[3]={}; DML_TENSOR_DESC t[3]={};
    for(UINT i=0;i<3;i++){
        b[i].DataType=DML_TENSOR_DATA_TYPE_FLOAT32;
        b[i].DimensionCount=4;b[i].Sizes=sizes[i];b[i].TotalTensorSizeInBytes=sizes[i][2]*sizes[i][3]*4;
        t[i]={DML_TENSOR_TYPE_BUFFER,&b[i]};
    }
    DML_GEMM_OPERATOR_DESC gemm={t,t+1,nullptr,t+2,DML_MATRIX_TRANSFORM_NONE,DML_MATRIX_TRANSFORM_NONE,1,1};
    DML_OPERATOR_DESC op={DML_OPERATOR_GEMM,&gemm};
    ComPtr<IDMLOperator> operation;ComPtr<IDMLCompiledOperator> compiled;
    HRESULT status=ml->CreateOperator(&op,IID_PPV_ARGS(&operation));printf("  CreateOperator=%08lx\n",status);
    if(SUCCEEDED(status)){status=ml->CompileOperator(operation.Get(),DML_EXECUTION_FLAG_NONE,IID_PPV_ARGS(&compiled));printf("  CompileOperator=%08lx\n",status);}
    ComPtr<IDMLCommandRecorder> recorder;
    HRESULT hr=ml->CreateCommandRecorder(IID_PPV_ARGS(&recorder));
    printf("  DML recorder=%08lx\n",hr);
    if(FAILED(hr))return hr;
    D3D12_COMMAND_QUEUE_DESC q={};q.Type=D3D12_COMMAND_LIST_TYPE_COMPUTE;
    ComPtr<ID3D12CommandQueue> queue;
    hr=d->CreateCommandQueue(&q,IID_PPV_ARGS(&queue));printf("  queue=%08lx\n",hr);
    if(FAILED(hr))return hr;
    ComPtr<ID3D12Fence> fence;
    hr=d->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence));printf("  fence=%08lx\n",hr);
    if(FAILED(hr))return hr;
    auto signal=[&](UINT64 value)->HRESULT{
        HANDLE event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        if(!event)return HRESULT_FROM_WIN32(GetLastError());
        HRESULT result=fence->SetEventOnCompletion(value,event);
        if(SUCCEEDED(result))result=queue->Signal(fence.Get(),value);
        if(SUCCEEDED(result) && WaitForSingleObject(event,3000)!=WAIT_OBJECT_0)result=HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        CloseHandle(event);
        if(fence->GetCompletedValue()!=value && SUCCEEDED(result))result=E_FAIL;
        if(value<=4 || FAILED(result))printf("  signal=%08lx completed=%llu\n",result,fence->GetCompletedValue());return result;
    };
    if(FAILED(hr=signal(1)))return hr;
    if(FAILED(hr=queue->Wait(fence.Get(),1)))return hr;
    D3D12_DESCRIPTOR_HEAP_DESC desc={D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,8,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    ComPtr<ID3D12DescriptorHeap> views;
    hr=d->CreateDescriptorHeap(&desc,IID_PPV_ARGS(&views));printf("  descriptor heap=%08lx\n",hr);
    if(FAILED(hr))return hr;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    hr=d->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&allocator));printf("  allocator=%08lx\n",hr);
    if(FAILED(hr))return hr;
    hr=d->CreateCommandList(0,q.Type,allocator.Get(),nullptr,IID_PPV_ARGS(&list));printf("  list=%08lx\n",hr);
    if(FAILED(hr))return hr;
    D3D12_RESOURCE_DESC r={D3D12_RESOURCE_DIMENSION_BUFFER,0,196608,1,1,1,DXGI_FORMAT_UNKNOWN,{1,0},D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    ComPtr<ID3D12Resource> src,dst;
    D3D12_HEAP_PROPERTIES p={D3D12_HEAP_TYPE_UPLOAD};
    hr=d->CreateCommittedResource(&p,D3D12_HEAP_FLAG_NONE,&r,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&src));
    printf("  upload=%08lx\n",hr);if(FAILED(hr))return hr;
    p.Type=D3D12_HEAP_TYPE_READBACK;r.Width=32768;
    hr=d->CreateCommittedResource(&p,D3D12_HEAP_FLAG_NONE,&r,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&dst));
    printf("  readback=%08lx\n",hr);if(FAILED(hr))return hr;
    void *data=nullptr;
    hr=src->Map(0,nullptr,&data);printf("  upload map=%08lx ptr=%p gpuVA=%llx/%llx\n",hr,data,src->GetGPUVirtualAddress(),dst->GetGPUVirtualAddress());if(FAILED(hr))return hr;
    for(UINT i=0;i<4096;i++)((BYTE*)data)[i]=(BYTE)(i*37+5);
    src->Unmap(0,nullptr);
    if(!Snapshot(d->GetAdapterLuid(),"buffers").Holds(idle,262144))return E_FAIL;
    list->CopyBufferRegion(dst.Get(),0,src.Get(),0,4096);
    hr=list->Close();printf("  close=%08lx\n",hr);if(FAILED(hr))return hr;
    ID3D12CommandList *commands[]={list.Get()};queue->ExecuteCommandLists(1,commands);
    if(FAILED(hr=signal(2)))return hr;
    if(FAILED(hr=dst->Map(0,nullptr,&data)))return hr;
    for(UINT i=0;i<4096;i++)if(((BYTE*)data)[i]!=(BYTE)(i*37+5)){hr=E_FAIL;break;}
    dst->Unmap(0,nullptr);if(FAILED(hr)||FAILED(status))return FAILED(hr)?hr:status;
    IDMLCompiledOperator *ops[]={compiled.Get()};ComPtr<IDMLOperatorInitializer> init;
    if(FAILED(hr=ml->CreateOperatorInitializer(1,ops,IID_PPV_ARGS(&init))))return hr;
    ComPtr<ID3D12Resource> tensor[3];
    p={D3D12_HEAP_TYPE_DEFAULT};
    r.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    DML_BUFFER_BINDING buffers[3]={};DML_BINDING_DESC bindings[3]={};
    for(UINT i=0;i<3;i++){
        r.Width=b[i].TotalTensorSizeInBytes;
        hr=d->CreateCommittedResource(&p,D3D12_HEAP_FLAG_NONE,&r,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,nullptr,IID_PPV_ARGS(&tensor[i]));
        printf("bind hr=%08lx\n",hr);if(FAILED(hr))return hr;
        printf("  bind %u VA=%llx size=%llu\n",i,tensor[i]->GetGPUVirtualAddress(),r.Width);
        buffers[i]={tensor[i].Get(),0,r.Width};bindings[i]={DML_BINDING_TYPE_BUFFER,&buffers[i]};
    }
    if(!Snapshot(d->GetAdapterLuid(),"tensors").Holds(idle,524288))return E_FAIL;
    if(!compute)return S_OK;
    // Signed binary fractions stress both sign and exponent reconstruction.
    std::vector<float> inputs(49152),expected(8192);
    unsigned seed=0x698;
    for(auto &x:inputs)x=(int((seed=1664525*seed+1013904223)>>25)-64)*0.25f;
    for(UINT i=0;i<64;i++)for(UINT k=0;k<256;k++)for(UINT j=0;j<128;j++)
        expected[i*128+j]+=inputs[i*256+k]*inputs[16384+k*128+j];
    if(FAILED(hr=src->Map(0,nullptr,&data)))return hr;
    memcpy(data,inputs.data(),196608);src->Unmap(0,nullptr);
    auto transition=[&](UINT i,D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after){
        D3D12_RESOURCE_BARRIER barrier={};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition={tensor[i].Get(),0,before,after};list->ResourceBarrier(1,&barrier);
    };
    auto id=d->GetAdapterLuid();
    if(FAILED(hr=list->Reset(allocator.Get(),nullptr)))return hr;
    for(UINT i=0;i<2;i++){
        transition(i,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyBufferRegion(tensor[i].Get(),0,src.Get(),i?65536:0,b[i].TotalTensorSizeInBytes);
        transition(i,D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    if(FAILED(hr=list->Close()))return hr;
    queue->ExecuteCommandLists(1,commands);if(FAILED(hr=signal(3)))return hr;
    auto before=Snapshot(id,"allocated"),prev=before;
    ComPtr<IDMLBindingTable> table[2];
    for(UINT i=0;i<2;i++){
        IDMLDispatchable *target=i?(IDMLDispatchable*)compiled.Get():(IDMLDispatchable*)init.Get();
        auto props=target->GetBindingProperties();
        printf("  bind stage=%u desc=%u tmp=%llu persist=%llu\n",i,props.RequiredDescriptorCount,props.TemporaryResourceSize,props.PersistentResourceSize);
        if(props.RequiredDescriptorCount>8||props.TemporaryResourceSize||props.PersistentResourceSize)return E_NOTIMPL;
        DML_BINDING_TABLE_DESC td={target,views->GetCPUDescriptorHandleForHeapStart(),views->GetGPUDescriptorHandleForHeapStart(),8};
        if(FAILED(hr=ml->CreateBindingTable(&td,IID_PPV_ARGS(&table[i]))))return hr;
        if(i){DML_BINDING_DESC inputs[3]={bindings[0],bindings[1],{}};table[i]->BindInputs(3,inputs);table[i]->BindOutputs(1,bindings+2);}
        if(FAILED(hr=list->Reset(allocator.Get(),nullptr)))return hr;
        auto heap=views.Get();list->SetDescriptorHeaps(1,&heap);
        recorder->RecordDispatch(list.Get(),target,table[i].Get());
        hr=list->Close();printf("  record stage=%u hr=%08lx\n",i,hr);if(FAILED(hr))return hr;
        if(!i){queue->ExecuteCommandLists(1,commands);if(FAILED(hr=signal(4)))return hr;}
    }
    UINT runs=0;bool clock=false;
    do{
        queue->ExecuteCommandLists(1,commands);++runs;
        if(FAILED(hr=signal(4+runs)))return hr;
        if(GetTickCount64()-prev.tick>=1000){prev=Snapshot(id,"load",&prev);if(!prev.Holds(idle,524288))return E_FAIL;clock|=prev.hz!=0;}
    }while(GetTickCount64()-before.tick<duration);
    auto after=Snapshot(id,"computed",&prev);clock|=after.hz!=0;
    if(FAILED(hr=list->Reset(allocator.Get(),nullptr)))return hr;
    transition(2,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(dst.Get(),0,tensor[2].Get(),0,32768);
    if(FAILED(hr=list->Close()))return hr;
    queue->ExecuteCommandLists(1,commands);if(FAILED(hr=signal(5+runs)))return hr;
    if(FAILED(hr=dst->Map(0,nullptr,&data)))return hr;
    UINT bad=0;
    for(UINT i=0;i<8192;i++)if(((float*)data)[i]!=expected[i]){
        if(!bad)printf("first mismatch %u expected=%g actual=%g\n",i,expected[i],((float*)data)[i]);++bad;
    }
    dst->Unmap(0,nullptr);
    printf("DirectML GEMM runs=%u HVX_jobs=%llu wrong=%u/8192\n",runs,after.dsp.Completed-before.dsp.Completed,bad);
    if(bad || after.time<=before.time || after.dsp.Completed-before.dsp.Completed!=16ull*runs || after.dsp.BusyUs<=before.dsp.BusyUs)return E_FAIL;
    if(!clock || !after.Holds(idle,524288))return E_FAIL;
    puts("PASS DirectML HVX GEMM");
    return S_OK;
}
int main(int argc,char **argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    bool compute=argc==2 && (!strcmp(argv[1],"--compute") || !strcmp(argv[1],"--load"));
    bool objects=compute || (argc==2 && !strcmp(argv[1],"--objects"));
    bool nativeOnly=argc==2 && !strcmp(argv[1],"--native");
    bool cases=nativeOnly || (argc==2 && !strcmp(argv[1],"--operators"));
    if(argc>1 && !cases && !objects)return 1;
    ComPtr<IDXCoreAdapterFactory> factory;
    if(FAILED(DXCoreCreateAdapterFactory(IID_PPV_ARGS(&factory))))return 2;
    unsigned npu=0,gpu=0,hardwareNpu=0;
    std::vector<LUID> seen;
    for(const auto& attr:{DXCORE_HARDWARE_TYPE_ATTRIBUTE_NPU,DXCORE_ADAPTER_ATTRIBUTE_D3D12_CORE_COMPUTE,DXCORE_ADAPTER_ATTRIBUTE_D3D12_GENERIC_ML,DXCORE_ADAPTER_ATTRIBUTE_D3D12_GRAPHICS,DXCORE_HARDWARE_TYPE_ATTRIBUTE_COMPUTE_ACCELERATOR}) {
        ComPtr<IDXCoreAdapterList> list;
        if(FAILED(factory->CreateAdapterList(1,&attr,IID_PPV_ARGS(&list))))continue;
        for(UINT i=0;i<list->GetAdapterCount();++i) {
            ComPtr<IDXCoreAdapter> a;
            if(FAILED(list->GetAdapter(i,IID_PPV_ARGS(&a))))return 3;
            bool hw=false;
            if(FAILED(a->GetProperty(DXCoreAdapterProperty::IsHardware,&hw)) || !hw)continue;
            LUID id{};
            if (FAILED(a->GetProperty(DXCoreAdapterProperty::InstanceLuid,&id))) return 4;
            bool duplicate=false;
            for (auto& old:seen) if (old.LowPart==id.LowPart && old.HighPart==id.HighPart) duplicate=true;
            if (duplicate) continue;
            seen.push_back(id);
            bool graphics=a->IsAttributeSupported(DXCORE_ADAPTER_ATTRIBUTE_D3D12_GRAPHICS);
            bool isGpu=graphics || a->IsAttributeSupported(DXCORE_HARDWARE_TYPE_ATTRIBUTE_GPU);
            bool isNpu=!isGpu && a->IsAttributeSupported(DXCORE_HARDWARE_TYPE_ATTRIBUTE_NPU);
            bool core=a->IsAttributeSupported(DXCORE_ADAPTER_ATTRIBUTE_D3D12_CORE_COMPUTE);
            bool generic=a->IsAttributeSupported(DXCORE_ADAPTER_ATTRIBUTE_D3D12_GENERIC_ML);
            if (isNpu) ++hardwareNpu;
            size_t size=0;
            a->GetPropertySize(DXCoreAdapterProperty::DriverDescription,&size);
            std::vector<char> desc(size+1);
            if (size) a->GetProperty(DXCoreAdapterProperty::DriverDescription,size,desc.data());
            printf("DXCore %s LUID=%08lx:%08lx GPU=%d NPU=%d GenericML=%d Core=%d\n",
                   desc.data(),id.HighPart,id.LowPart,isGpu,isNpu,generic,core);
            ComPtr<ID3D12Device> dev;
            auto level=graphics?D3D_FEATURE_LEVEL_11_0:(generic || !core)?D3D_FEATURE_LEVEL_1_0_GENERIC:D3D_FEATURE_LEVEL_1_0_CORE;
            auto hr=D3D12CreateDevice(a.Get(),level,IID_PPV_ARGS(&dev));
            printf("  D3D12 FL=%04x hr=%08lx\n",level,hr);
            if (FAILED(hr)) continue;
            LUID actual=dev->GetAdapterLuid();
            if (actual.LowPart!=id.LowPart || actual.HighPart!=id.HighPart) return 5;
            ComPtr<IDMLDevice> ml;
            hr=DMLCreateDevice(dev.Get(),DML_CREATE_DEVICE_FLAG_NONE,IID_PPV_ARGS(&ml));
            printf("  DirectML hr=%08lx\n",hr);
            if (FAILED(hr)) continue;
            if(isNpu && cases){
                auto before=Snapshot(id,"operators-start");
                hr=elish::Cases(dev.Get(),ml.Get(),nativeOnly);
                auto after=Snapshot(id,"operators-end",&before);
                if(FAILED(hr)||after.dsp.Completed<=before.dsp.Completed||!after.Holds(before,0))return 14;
                puts("PASS DirectML operator cases");
            }
            if(isNpu && objects){
                auto idle=Snapshot(id,"idle");hr=CheckObjects(dev.Get(),ml.Get(),compute,compute && !strcmp(argv[1],"--load")?14000:0,idle);
                if(compute)Sleep(1500);
                auto end=Snapshot(id,"released");
                if(SUCCEEDED(hr) && (!end.Holds(idle,0) || (compute && end.hz)))hr=E_FAIL;
                if(SUCCEEDED(hr))puts("PASS VidMm segment and process residency");
                printf("  D3D12 object test=%08lx\n",hr);
                if(FAILED(hr))return 13;
            }
            if (isNpu) ++npu;
            if (isGpu) ++gpu;
        }
    }
    printf("DXCore hardware NPU=%u\nDirectML hardware available GPU=%u NPU=%u\n",hardwareNpu,gpu,npu);
    return npu?0:(hardwareNpu?12:gpu?10:11);
}
