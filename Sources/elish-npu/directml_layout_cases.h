#pragma once
template<class Run> static void LayoutCases(Run &run){
    TestTensor a(1,1,2,2),b(1,1,2,2),o(1,1,2,2),row(1,1,1,2),r(1,1,1,2),z(1,1,1,2),col(1,1,2,1),v(1,1,2,1),ind(1,1,2,1),scalar(1,1,1,1);
    a.data={1,2,3,4};b.data={5,6,7,8};row.data={5,6};col.data={2,1};
    UINT full[]={1,1,2,2},start[]={0,0,1,0},end[]={0,0,0,0},sz[]={1,1,1,2},step[]={1,1,1,1},rep[]={1,1,2,1};
    INT stride[]={1,1,1,1},rev[]={1,1,1,-1};DML_SCALAR_UNION value={};value.Float32=9;
#define CASE(T,...) { DML_##T##_OPERATOR_DESC p={__VA_ARGS__};auto go=[&](std::initializer_list<Buffer> in,TestTensor &out,std::initializer_list<TestTensor*> others={}){run(#T,DML_OPERATOR_##T,&p,in,out,others);};
#define END(...) go(__VA_ARGS__); }
    CASE(SLICE,&a.tensor,&r.tensor,4,start,sz,step) r.data={3,4};END({a.View()},r)
    CASE(SLICE1,&a.tensor,&o.tensor,4,end,full,rev) o.data={2,1,4,3};END({a.View()},o)
    CASE(SLICE_GRAD,&row.tensor,&o.tensor,4,start,sz,stride) o.data={0,0,5,6};END({row.View()},o)
    CASE(PADDING,&row.tensor,&o.tensor,DML_PADDING_MODE_CONSTANT,9,4,start,end) o.data={9,9,5,6};END({row.View()},o)
    CASE(PADDING1,&row.tensor,&o.tensor,DML_PADDING_MODE_EDGE,DML_TENSOR_DATA_TYPE_FLOAT32,value,4,start,end) o.data={5,6,5,6};END({row.View()},o)
    CASE(TILE,&row.tensor,&o.tensor,4,rep) o.data={5,6,5,6};END({row.View()},o)
    DML_TENSOR_DESC split[]={r.tensor,z.tensor},join[]={row.tensor,row.tensor};
    CASE(SPLIT,&a.tensor,2,split,2) r.data={1,2};z.data={3,4};END({a.View()},r,{&z})
    CASE(JOIN,2,join,&o.tensor,2) o.data={5,6,5,6};END({row.View(),row.View()},o)
    TestTensor d(1,4,1,1),flat(1,4,1,1);d.data={1,2,3,4};
    CASE(DEPTH_TO_SPACE,&d.tensor,&o.tensor,2) o.data=d.data;END({d.View()},o)
    CASE(DEPTH_TO_SPACE1,&d.tensor,&o.tensor,2,DML_DEPTH_SPACE_ORDER_DEPTH_COLUMN_ROW) o.data=d.data;END({d.View()},o)
    CASE(SPACE_TO_DEPTH,&a.tensor,&flat.tensor,2) flat.data=d.data;END({a.View()},flat)
    CASE(SPACE_TO_DEPTH1,&a.tensor,&flat.tensor,2,DML_DEPTH_SPACE_ORDER_DEPTH_COLUMN_ROW) flat.data=d.data;END({a.View()},flat)
    TestTensor channels(1,2,2,2),depth(1,8,1,1);channels.data={1,2,3,4,5,6,7,8};
    CASE(SPACE_TO_DEPTH1,&channels.tensor,&depth.tensor,2,DML_DEPTH_SPACE_ORDER_DEPTH_COLUMN_ROW) depth.data={1,5,2,6,3,7,4,8};END({channels.View()},depth)
    CASE(SPACE_TO_DEPTH1,&channels.tensor,&depth.tensor,2,DML_DEPTH_SPACE_ORDER_COLUMN_ROW_DEPTH) depth.data=channels.data;END({channels.View()},depth)
    CASE(DIAGONAL_MATRIX,&o.tensor,0,9) o.data={9,0,0,9};END({},o)
    CASE(DIAGONAL_MATRIX1,&a.tensor,&o.tensor,DML_TENSOR_DATA_TYPE_FLOAT32,value,0,1) o.data={9,2,3,9};END({a.View()},o)
    UINT axis=3;
    CASE(TOP_K,&a.tensor,&v.tensor,&ind.tensor,3,1) v.data={2,4};ind.Words({1,1});END({a.View()},v,{&ind})
    CASE(TOP_K1,&a.tensor,&v.tensor,&ind.tensor,3,1,DML_AXIS_DIRECTION_INCREASING) v.data={1,3};ind.Words({0,0});END({a.View()},v,{&ind})
    CASE(ARGMIN,&a.tensor,&ind.tensor,1,&axis,DML_AXIS_DIRECTION_INCREASING) ind.Words({0,0});END({a.View()},ind)
    CASE(ARGMAX,&a.tensor,&ind.tensor,1,&axis,DML_AXIS_DIRECTION_INCREASING) ind.Words({1,1});END({a.View()},ind)
    TestTensor cond(1,1,2,2),indices(1,1,2,2),ix(1,1,1,2),pairs(1,1,2,2),vals(1,1,1,2);
    cond.Bytes({1,0,0,1});indices.Words({1,0,1,0});ix.Words({1,0});pairs.Words({0,1,1,0});vals.data={0,3};
    CASE(ELEMENT_WISE_IF,&cond.tensor,&a.tensor,&b.tensor,&o.tensor) o.data={1,6,7,4};END({cond.View(),a.View(),b.View()},o)
    CASE(GATHER,&a.tensor,&ix.tensor,&o.tensor,3,1) o.data={2,1,4,3};END({a.View(),ix.View()},o)
    CASE(GATHER_ELEMENTS,&a.tensor,&indices.tensor,&o.tensor,3) o.data={2,1,4,3};END({a.View(),indices.View()},o)
    CASE(SCATTER,&a.tensor,&indices.tensor,&b.tensor,&o.tensor,3) o.data={6,5,8,7};END({a.View(),indices.View(),b.View()},o)
    CASE(GATHER_ND,&a.tensor,&pairs.tensor,&r.tensor,2,2) r.data={2,3};END({a.View(),pairs.View()},r)
    CASE(GATHER_ND1,&a.tensor,&pairs.tensor,&r.tensor,2,2,0) r.data={2,3};END({a.View(),pairs.View()},r)
    CASE(SCATTER_ND,&a.tensor,&pairs.tensor,&row.tensor,&o.tensor,2,2) o.data={1,5,6,4};END({a.View(),pairs.View(),row.View()},o)
    ind.Words({2,1});
    CASE(REVERSE_SUBSEQUENCES,&a.tensor,&ind.tensor,&o.tensor,3) o.data={2,1,3,4};END({a.View(),ind.View()},o)
    ind.Words({1,0});
    CASE(ONE_HOT,&ind.tensor,&vals.tensor,&o.tensor,3) o.data={0,3,3,0};END({ind.View(),vals.View()},o)
    ind.Words({1,3});
    CASE(MAX_UNPOOLING,&col.tensor,&ind.tensor,&o.tensor) o.data={0,2,0,1};END({col.View(),ind.View()},o)
    TestTensor coords(1,1,4,4);coords.Words({0,0,0,0,0,0,0,1,0,0,1,0,0,0,1,1});scalar.Words({4});
    CASE(NONZERO_COORDINATES,&a.tensor,&scalar.tensor,&coords.tensor) END({a.View()},scalar,{&coords})
    TestTensor u(1,1,2,2),scale(1,1,2,2),point(1,1,2,2),uo(1,1,2,2);u.Bytes({3,5,7,9});uo.Bytes();scale.data={.5f,.5f,.5f,.5f};point.Bytes({1,1,1,1});
    CASE(CAST,&u.tensor,&o.tensor) o.data={3,5,7,9};END({u.View()},o)
    CASE(ELEMENT_WISE_QUANTIZE_LINEAR,&a.tensor,&scale.tensor,&point.tensor,&uo.tensor) uo.data={3,5,7,9};END({a.View(),scale.View(),point.View()},uo)
    CASE(ELEMENT_WISE_DEQUANTIZE_LINEAR,&u.tensor,&scale.tensor,&point.tensor,&o.tensor) o.data=a.data;END({u.View(),scale.View(),point.View()},o)
    DML_TENSOR_DESC qp[]={scale.tensor,point.tensor};
    CASE(QUANTIZE,&a.tensor,DML_QUANTIZATION_TYPE_SCALE_ZERO_POINT,2,qp,&uo.tensor) uo.data={3,5,7,9};END({a.View(),scale.View(),point.View()},uo)
    CASE(DEQUANTIZE,&u.tensor,DML_QUANTIZATION_TYPE_SCALE_ZERO_POINT,2,qp,&o.tensor) o.data=a.data;END({u.View(),scale.View(),point.View()},o)
    float bias=1;CASE(VALUE_SCALE_2D,&a.tensor,&o.tensor,2,1,&bias) o.data={3,5,7,9};END({a.View()},o)
    TestTensor s(1,1,1,1),zp(1,1,1,1);s.data={.5f};zp.Bytes({1});
    CASE(ELEMENT_WISE_QUANTIZED_LINEAR_ADD,&u.tensor,&s.tensor,&zp.tensor,&u.tensor,&s.tensor,&zp.tensor,&s.tensor,&zp.tensor,&uo.tensor)
        uo.data={5,9,13,17};END({u.View(),s.View(),zp.View(),u.View(),s.View(),zp.View(),s.View(),zp.View()},uo)
    CASE(DYNAMIC_QUANTIZE_LINEAR,&a.tensor,&uo.tensor,&s.tensor,&zp.tensor) uo.data={64,127,191,255};s.data={4.f/255};zp.data={0};END({a.View()},uo,{&s,&zp})
#undef CASE
#undef END
}
