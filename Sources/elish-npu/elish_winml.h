#pragma once
#include <windows.h>
#include <winioctl.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.AI.MachineLearning.h>
#include <windows.ai.machinelearning.native.h>
#include <MLOperatorAuthor.h>
#include "elish_ml.h"

namespace elish {
using namespace winrt;
using namespace Windows::AI::MachineLearning;
using Type = MLOperatorTensorDataType;
inline HRESULT QueryAccelerator(ELISH_ML_STATUS& status) noexcept {
    status={};
    HANDLE h=CreateFileW(ELISH_CDSP_PATH,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
    if(h==INVALID_HANDLE_VALUE)return HRESULT_FROM_WIN32(GetLastError());
    DWORD n=0;
    BOOL ok=DeviceIoControl(h,ELISH_QUERY_ML,nullptr,0,&status,sizeof status,&n,nullptr);
    DWORD e=GetLastError(); CloseHandle(h);
    if(!ok)return HRESULT_FROM_WIN32(e);
    return n==sizeof status && status.version==1 ? S_OK : E_UNEXPECTED;
}
struct Kernel : implements<Kernel,IMLOperatorKernel> {
    HRESULT __stdcall Compute(IMLOperatorKernelContext* ctx) noexcept override try {
        com_ptr<IMLOperatorTensor> a,b,c;
        check_hresult(ctx->GetInputTensor(0,a.put()));
        check_hresult(ctx->GetInputTensor(1,b.put()));
        check_hresult(ctx->GetOutputTensor(0,c.put()));
        auto valid=[](auto& t,Type type,uint32_t m,uint32_t n){
            uint32_t dims[2]={};
            return t && t->IsCpuData() && t->GetTensorDataType()==type && t->GetDimensionCount()==2 &&
                SUCCEEDED(t->GetShape(2,dims)) && dims[0]==m && dims[1]==n && t->GetData();
        };
        if(!valid(a,Type::UInt8,64,256)||!valid(b,Type::UInt8,256,128)||!valid(c,Type::Int32,64,128)) return E_INVALIDARG;
        auto in=std::make_unique<ELISH_ML_INPUT>();
        memcpy(in->a,a->GetData(),sizeof in->a);memcpy(in->b,b->GetData(),sizeof in->b);
        HANDLE h=CreateFileW(ELISH_CDSP_PATH,GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
        if(h==INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
        DWORD bytes=0;
        BOOL ok=DeviceIoControl(h,ELISH_MATMUL,in.get(),sizeof *in,c->GetData(),sizeof(ELISH_ML_OUTPUT),&bytes,nullptr);
        DWORD err=GetLastError(); CloseHandle(h);
        if(!ok) return HRESULT_FROM_WIN32(err);
        return bytes==sizeof(ELISH_ML_OUTPUT)?S_OK:E_FAIL;
    } catch (...) {return to_hresult();}
};
struct Factory : implements<Factory,IMLOperatorKernelFactory,IMLOperatorShapeInferrer> {
    HRESULT __stdcall CreateKernel(IMLOperatorKernelCreationContext*,IMLOperatorKernel** k) noexcept override try {
        *k=make_self<Kernel>().as<IMLOperatorKernel>().detach();return S_OK;
    } catch (...) {return to_hresult();}
    HRESULT __stdcall InferOutputShapes(IMLOperatorShapeInferenceContext* ctx) noexcept override {
        uint32_t shape[]={64,128};return ctx->SetOutputTensorShape(0,2,shape);
    }
};
struct Provider : implements<Provider,ILearningModelOperatorProvider,ILearningModelOperatorProviderNative> {
    com_ptr<IMLOperatorRegistry> registry;
    Provider(){
        static auto dll=LoadLibraryExW(L"Windows.AI.MachineLearning.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!dll) throw_last_error();
        auto create=reinterpret_cast<decltype(&MLCreateOperatorRegistry)>(GetProcAddress(dll,"MLCreateOperatorRegistry"));
        if(!create) throw_last_error();
        check_hresult(create(registry.put()));
        MLOperatorSchemaEdgeDescription edges[3]={};
        for(int i=0;i<3;i++){
            edges[i].edgeDescription.edgeType=MLOperatorEdgeType::Tensor;
            edges[i].edgeDescription.tensorDataType=i==2?Type::Int32:Type::UInt8;
        }
        MLOperatorSetId ops={"com.xiaomi.elish",1};
        MLOperatorSchemaDescription schema={"HvxMatMul",1,edges,2,edges+2,1};
        const auto* ptr=&schema;
        auto factory=make_self<Factory>();
        auto shape=factory.as<IMLOperatorShapeInferrer>();
        check_hresult(registry->RegisterOperatorSetSchema(&ops,0,&ptr,1,nullptr,shape.get()));
        // CPU specifies the memory location of the tensors. Compute invokes HVX.
        MLOperatorKernelDescription kernel={ops.domain,schema.name,1,MLOperatorExecutionType::Cpu};
        check_hresult(registry->RegisterOperatorKernel(&kernel,factory.as<IMLOperatorKernelFactory>().get(),shape.get()));
    }
    HRESULT __stdcall GetRegistry(IMLOperatorRegistry** r) noexcept override { registry.copy_to(r);return S_OK; }
};
}

