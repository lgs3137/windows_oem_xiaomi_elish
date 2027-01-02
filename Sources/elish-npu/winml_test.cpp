#include "elish_winml.h"
#include <cstdio>
using namespace winrt;
using namespace Windows::AI::MachineLearning;
int wmain(int argc, wchar_t **argv) try {
    if(argc!=2)return 1;
    init_apartment();
    ELISH_ML_STATUS before{},after{};
    check_hresult(elish::QueryAccelerator(before));
    if(!before.ready)return 5;
    auto provider=make<elish::Provider>();
    auto model=LearningModel::LoadFromFilePath(argv[1],provider);
    LearningModelSession session(model);
    auto x=std::make_unique<ELISH_ML_INPUT>();
    for (unsigned r=0;r<3;r++) {
        for(size_t i=0;i<sizeof *x;i++) reinterpret_cast<uint8_t*>(x.get())[i]=(i*37+i/23+53*r)&255;
        LearningModelBinding binding(session);
        binding.Bind(L"A",TensorUInt8Bit::CreateFromArray({64,256},{&x->a[0][0],sizeof x->a}));
        binding.Bind(L"B",TensorUInt8Bit::CreateFromArray({256,128},{&x->b[0][0],sizeof x->b}));
        auto result=session.Evaluate(binding,L"hvx");
        auto y=result.Outputs().Lookup(L"C").as<TensorInt32Bit>().GetAsVectorView();
        if(y.Size()!=8192)return 3;
        for(int i=0;i<64;i++) for(int j=0;j<128;j++){
            int s=0;for(int k=0;k<256;k++)s+=x->a[i][k]*x->b[k][j];
            if(y.GetAt(128*i+j)!=s){printf("wrong output %d,%d\n",i,j);return 4;}
        }
        printf("PASS Windows ML HvxMatMul round=%u checked=8192 first=%d\n",r,y.GetAt(0));
    }
    check_hresult(elish::QueryAccelerator(after));
    printf("CDSP HVX hardware completed=%u failed=%u\n",after.completed-before.completed,after.failed-before.failed);
    if(!after.ready || after.completed-before.completed<3 || after.failed!=before.failed)return 6;
    return 0;
} catch(hresult_error const& ex){wprintf(L"WinML failed %08x %ls\n",(unsigned)ex.code(),ex.message().c_str());return 2;}
