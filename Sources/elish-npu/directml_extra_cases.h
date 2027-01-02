#pragma once
template<class Run> static void ExtraCases(Run &run){
    TestTensor a(1,2,2,2),b(1,2,2,2),y(1,2,2,2);
    a.data={-2,-1,1,2,2,-1,1,-2};b.data={-2,1,0,0,1,-1,3,1};
    DML_ELEMENT_WISE_ADD1_OPERATOR_DESC add={&a.tensor,&b.tensor,&y.tensor};
    y.data={-4,0,1,2,3,-2,4,-1};run("ADD1",DML_OPERATOR_ELEMENT_WISE_ADD1,&add,{a.View(),b.View()},y);
    DML_SCALAR_UNION lo={},hi={};lo.Float32=-1.5f;hi.Float32=1.5f;
    DML_ELEMENT_WISE_CLIP1_OPERATOR_DESC clip={&a.tensor,&y.tensor,nullptr,DML_TENSOR_DATA_TYPE_FLOAT32,lo,hi};
    y.data={-1.5f,-1,1,1.5f,1.5f,-1,1,-1.5f};run("CLIP1",DML_OPERATOR_ELEMENT_WISE_CLIP1,&clip,{a.View()},y);
    DML_ELEMENT_WISE_CLIP_GRAD1_OPERATOR_DESC grad={&a.tensor,&b.tensor,&y.tensor,DML_TENSOR_DATA_TYPE_FLOAT32,lo,hi};
    y.data={0,1,0,0,0,-1,3,0};run("CLIP_GRAD1",DML_OPERATOR_ELEMENT_WISE_CLIP_GRAD1,&grad,{a.View(),b.View()},y);
    DML_FILL_VALUE_CONSTANT_OPERATOR_DESC fill={&y.tensor,DML_TENSOR_DATA_TYPE_FLOAT32,hi};
    y.data.assign(8,1.5f);run("FILL_VALUE_CONSTANT",DML_OPERATOR_FILL_VALUE_CONSTANT,&fill,{},y);
    DML_FILL_VALUE_SEQUENCE_OPERATOR_DESC seq={&y.tensor,DML_TENSOR_DATA_TYPE_FLOAT32,lo,hi};
    for(int i=0;i<8;i++)y.data[i]=1.5f*(i-1);
    run("FILL_VALUE_SEQUENCE",DML_OPERATOR_FILL_VALUE_SEQUENCE,&seq,{},y);
    DML_CUMULATIVE_SUMMATION_OPERATOR_DESC sum={&a.tensor,&y.tensor,1,DML_AXIS_DIRECTION_DECREASING,TRUE};
    y.data={2,-1,1,-2,0,0,0,0};run("CUMULATIVE_SUMMATION",DML_OPERATOR_CUMULATIVE_SUMMATION,&sum,{a.View()},y);
    DML_CUMULATIVE_PRODUCT_OPERATOR_DESC prod={&a.tensor,&y.tensor,2,DML_AXIS_DIRECTION_INCREASING,FALSE};
    y.data={-2,-1,-2,-2,2,-1,2,2};run("CUMULATIVE_PRODUCT",DML_OPERATOR_CUMULATIVE_PRODUCT,&prod,{a.View()},y);
    DML_LP_NORMALIZATION_OPERATOR_DESC lp={&a.tensor,&y.tensor,3,1.e-8f,2};
    for(UINT i=0;i<8;i++)y.data[i]=a.data[i]/std::sqrt(5.f);
    run("LP_NORMALIZATION",DML_OPERATOR_LP_NORMALIZATION,&lp,{a.View()},y);
    UINT axes[]={2,3};
    DML_MEAN_VARIANCE_NORMALIZATION_OPERATOR_DESC mv={&a.tensor,nullptr,nullptr,&y.tensor,FALSE,TRUE,.125f};
    DML_MEAN_VARIANCE_NORMALIZATION1_OPERATOR_DESC mv1={&a.tensor,nullptr,nullptr,&y.tensor,2,axes,TRUE,.125f};
    DML_MEAN_VARIANCE_NORMALIZATION2_OPERATOR_DESC mv2={&a.tensor,nullptr,nullptr,&y.tensor,2,axes,TRUE,TRUE,.125f};
    auto norm=[&](const char *name,DML_OPERATOR_TYPE type,const void *op){
        for(UINT i=0;i<8;i++)y.data[i]=a.data[i]/std::sqrt(2.625f);
        run(name,type,op,{a.View(),{},{}},y);
    };
    norm("MVN",DML_OPERATOR_MEAN_VARIANCE_NORMALIZATION,&mv);
    norm("MVN1",DML_OPERATOR_MEAN_VARIANCE_NORMALIZATION1,&mv1);
    norm("MVN2",DML_OPERATOR_MEAN_VARIANCE_NORMALIZATION2,&mv2);
    UINT crossAxis=1;
    mv2.Axes=&crossAxis;mv2.AxisCount=1;mv2.UseVariance=FALSE;
    for(UINT i=0;i<8;i++)y.data[i]=.5f*(a.data[i]-a.data[i^4]);
    run("MVN2-channel-mean",DML_OPERATOR_MEAN_VARIANCE_NORMALIZATION2,&mv2,{a.View(),{},{}},y);
    auto byteTensor=[](TestTensor &v){v.buf.DataType=DML_TENSOR_DATA_TYPE_UINT8;v.buf.TotalTensorSizeInBytes=8;};
    byteTensor(y);
#define BINARY(name,...) { DML_ELEMENT_WISE_##name##_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor}; \
    y.data={__VA_ARGS__};run(#name,DML_OPERATOR_ELEMENT_WISE_##name,&op,{a.View(),b.View()},y); }
#define UNARY(name,...) { DML_ELEMENT_WISE_##name##_OPERATOR_DESC op={&a.tensor,&y.tensor}; \
    y.data={__VA_ARGS__};run(#name,DML_OPERATOR_ELEMENT_WISE_##name,&op,{a.View()},y); }
    BINARY(LOGICAL_EQUALS,1,0,0,0,0,1,0,0);
    BINARY(LOGICAL_GREATER_THAN,0,0,1,1,1,0,0,0);
    BINARY(LOGICAL_LESS_THAN,0,1,0,0,0,0,1,1);
    BINARY(LOGICAL_GREATER_THAN_OR_EQUAL,1,0,1,1,1,1,0,0);
    BINARY(LOGICAL_LESS_THAN_OR_EQUAL,1,1,0,0,0,1,1,1);
    a.data={INFINITY,-INFINITY,NAN,1,-1,0,NAN,2};
    UNARY(IS_NAN,0,0,1,0,0,0,1,0);
    UNARY(IS_INFINITY,1,1,0,0,0,0,0,0);
    byteTensor(a);byteTensor(b);
    BYTE u[]={0,1,0,1,1,0,1,0},v[]={0,0,1,1,0,1,1,0};
    memcpy(a.data.data(),u,sizeof u);memcpy(b.data.data(),v,sizeof v);
    BINARY(LOGICAL_AND,0,0,0,1,0,0,1,0);
    BINARY(LOGICAL_OR,0,1,1,1,1,1,1,0);
    BINARY(LOGICAL_XOR,0,1,1,0,1,1,0,0);
    UNARY(LOGICAL_NOT,1,0,1,0,0,1,0,1);
#undef BINARY
#undef UNARY
    UINT left[]={0,1,3,7,0x80000001,0x7fffffff,0xff00ff00,0x12345678},right[]={1,2,3,4,1,3,4,8};
    for(auto p:{&a,&b,&y}){p->buf.DataType=DML_TENSOR_DATA_TYPE_UINT32;p->buf.TotalTensorSizeInBytes=32;}
    memcpy(a.data.data(),left,sizeof left);memcpy(b.data.data(),right,sizeof right);
#define BITS(name,expr) { DML_ELEMENT_WISE_##name##_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor}; \
    for(UINT i=0;i<8;i++){UINT x=left[i],z=right[i],r=(expr);memcpy(&y.data[i],&r,4);} \
    run(#name,DML_OPERATOR_ELEMENT_WISE_##name,&op,{a.View(),b.View()},y); }
    BITS(BIT_AND,x&z);BITS(BIT_OR,x|z);BITS(BIT_XOR,x^z);BITS(BIT_SHIFT_LEFT,x<<z);BITS(BIT_SHIFT_RIGHT,x>>z);
#undef BITS
    DML_ELEMENT_WISE_BIT_NOT_OPERATOR_DESC bn={&a.tensor,&y.tensor};
    for(UINT i=0;i<8;i++){UINT r=~left[i];memcpy(&y.data[i],&r,4);}
    run("BIT_NOT",DML_OPERATOR_ELEMENT_WISE_BIT_NOT,&bn,{a.View()},y);
    DML_ELEMENT_WISE_BIT_COUNT_OPERATOR_DESC bc={&a.tensor,&y.tensor};
    UINT counts[]={0,1,2,3,2,31,16,13};memcpy(y.data.data(),counts,32);
    run("BIT_COUNT",DML_OPERATOR_ELEMENT_WISE_BIT_COUNT,&bc,{a.View()},y);
}
