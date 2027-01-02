#pragma once
template<class Run> static void SpatialCases(Run &run){
#define CASE(T,...) { DML_##T##_OPERATOR_DESC p={__VA_ARGS__};auto go=[&](std::initializer_list<Buffer> in,TestTensor &out,std::initializer_list<TestTensor*> others={}){run(#T,DML_OPERATOR_##T,&p,in,out,others);};
#define END(...) go(__VA_ARGS__); }
    TestTensor a(1,1,2,2),z(1,1,1,1),i(1,1,1,1),o(1,1,2,2),g(1,1,1,1),u(1,1,2,2),uo(1,1,1,1),s(1,1,1,1),zp(1,1,1,1);
    a.data={1,2,3,4};g.data={8};UINT w[]={2,2},one[]={1,1},zero[]={0,0};
    CASE(LP_POOLING,&a.tensor,&z.tensor,2,one,w,zero,zero,2) z.data={std::sqrt(30.f)};END({a.View()},z)
    CASE(LP_POOLING1,&a.tensor,&z.tensor,2,one,w,zero,zero,one,1) z.data={10};END({a.View()},z)
    i.Words({3});CASE(MAX_POOLING1,&a.tensor,&z.tensor,&i.tensor,2,one,w,zero,zero) z.data={4};END({a.View()},z,{&i})
    i.Words({3});CASE(MAX_POOLING2,&a.tensor,&z.tensor,&i.tensor,2,one,w,zero,zero,one) z.data={4};END({a.View()},z,{&i})
    CASE(AVERAGE_POOLING1,&a.tensor,&z.tensor,2,one,w,zero,zero,one,FALSE) z.data={2.5f};END({a.View()},z)
    CASE(MAX_POOLING_GRAD,&a.tensor,&g.tensor,&o.tensor,2,one,w,zero,zero,one) o.data={0,0,0,8};END({a.View(),g.View()},o)
    CASE(AVERAGE_POOLING_GRAD,&g.tensor,&o.tensor,2,one,w,zero,zero,FALSE) o.data={2,2,2,2};END({g.View()},o)
    u.Bytes({1,3,5,7});uo.Bytes();s.data={.5f};zp.Bytes({1});
    CASE(QUANTIZED_LINEAR_AVERAGE_POOLING,&u.tensor,&s.tensor,&zp.tensor,&s.tensor,&zp.tensor,&uo.tensor,2,one,w,zero,zero,one,FALSE)
        uo.data={4};END({u.View(),s.View(),zp.View(),s.View(),zp.View()},uo)
    auto nn=DML_INTERPOLATION_MODE_NEAREST_NEIGHBOR;auto linear=DML_INTERPOLATION_MODE_LINEAR;auto down=DML_AXIS_DIRECTION_DECREASING;
    auto mean=DML_REDUCE_FUNCTION_AVERAGE;
    float scales[]={1,1,2,2},before[]={.5f,.5f,.5f,.5f},after[]={-.5f,-.5f,-.5f,-.5f};
    TestTensor big(1,1,4,4);auto expected=std::vector<float>{1,1,2,2,1,1,2,2,3,3,4,4,3,3,4,4};
    CASE(UPSAMPLE_2D,&a.tensor,&big.tensor,{2,2},nn) big.data=expected;END({a.View()},big)
    CASE(RESAMPLE,&a.tensor,&big.tensor,nn,4,scales) big.data=expected;END({a.View()},big)
    CASE(RESAMPLE1,&a.tensor,&big.tensor,nn,4,scales,before,after) big.data=expected;END({a.View()},big)
    CASE(RESAMPLE2,&a.tensor,&big.tensor,nn,down,4,scales,before,after) big.data=expected;END({a.View()},big)
    CASE(RESAMPLE3,&a.tensor,&big.tensor,nn,down,4,scales,before,after,FALSE) big.data=expected;END({a.View()},big)
    CASE(RESAMPLE_GRAD,&a.tensor,&z.tensor,linear,4,scales,before,after) z.data={10};END({a.View()},z)
    CASE(RESAMPLE_GRAD1,&a.tensor,&z.tensor,linear,down,4,scales,before,after) z.data={10};END({a.View()},z)
    TestTensor roi(1,1,1,5),box(1,1,1,4);roi.data={0,0,0,1,1};box.data={0,0,2,2};i.Words({0});
    CASE(ROI_POOLING,&a.tensor,&roi.tensor,&z.tensor,1,{1,1}) z.data={4};END({a.View(),roi.View()},z)
    CASE(ROI_ALIGN,&a.tensor,&box.tensor,&i.tensor,&z.tensor,mean,linear,1,1,0,1,1) z.data={2.5f};END({a.View(),box.View(),i.View()},z)
    CASE(ROI_ALIGN1,&a.tensor,&box.tensor,&i.tensor,&z.tensor,mean,linear,1,1,.5f,-.5f,0,1,1,FALSE) z.data={2.5f};END({a.View(),box.View(),i.View()},z)
    CASE(ROI_ALIGN_GRAD,nullptr,&g.tensor,&box.tensor,&i.tensor,&o.tensor,nullptr,mean,linear,1,1,.5f,-.5f,1,1,FALSE) o.data={2,2,2,2};END({{},g.View(),box.View(),i.View()},o)
    TestTensor patches(1,1,4,1);patches.Rank(3);
    CASE(UNFOLD,&a.tensor,&patches.tensor,2,w,one,one,zero,zero) patches.data=a.data;END({a.View()},patches)
    patches.data=a.data;
    CASE(FOLD,&patches.tensor,&o.tensor,2,w,one,one,zero,zero) o.data=a.data;END({patches.View()},o)
    TestTensor mu(1,1,1,1),var(1,1,1,1),bias(1,1,1,1),scale(1,1,1,1),dm(1,1,1,1),dv(1,1,1,1),grad(1,1,2,2);
    mu.data={2.5f};var.data={1.25f};scale.data={2};bias.data={1};grad.data={1,1,1,1};float eps=.75f,t=std::sqrt(2.f);
    auto normal=std::vector<float>{1-1.5f*t,1-.5f*t,1+.5f*t,1+1.5f*t};
    CASE(BATCH_NORMALIZATION,&a.tensor,&mu.tensor,&var.tensor,&scale.tensor,&bias.tensor,&o.tensor,TRUE,eps) o.data=normal;END({a.View(),mu.View(),var.View(),scale.View(),bias.View()},o)
    CASE(BATCH_NORMALIZATION_TRAINING,&a.tensor,&scale.tensor,&bias.tensor,nullptr,&o.tensor,&dm.tensor,&dv.tensor,eps) o.data=normal;dm.data=mu.data;dv.data=var.data;END({a.View(),scale.View(),bias.View()},o,{&dm,&dv})
    CASE(BATCH_NORMALIZATION_GRAD,&a.tensor,&grad.tensor,&mu.tensor,&var.tensor,&scale.tensor,&o.tensor,&dm.tensor,&dv.tensor,eps) o.data={t,t,t,t};dm.data={0};dv.data={4};END({a.View(),grad.View(),mu.View(),var.View(),scale.View()},o,{&dm,&dv})
    CASE(BATCH_NORMALIZATION_TRAINING_GRAD,&a.tensor,&grad.tensor,&mu.tensor,&var.tensor,&scale.tensor,&o.tensor,&dm.tensor,&dv.tensor,eps) o.data={0,0,0,0};dm.data={0};dv.data={4};END({a.View(),grad.View(),mu.View(),var.View(),scale.View()},o,{&dm,&dv})
    CASE(LOCAL_RESPONSE_NORMALIZATION,&a.tensor,&o.tensor,TRUE,3,3,1,1) o.data={.5f,.4f,.3f,4.f/17};END({a.View()},o)
    CASE(LOCAL_RESPONSE_NORMALIZATION_GRAD,&a.tensor,&grad.tensor,&o.tensor,TRUE,3,3,1,1) o.data={0,-3.f/25,-8.f/100,-15.f/289};END({a.View(),grad.View()},o)
    TestTensor m(1,1,2,2),v(1,1,2,2),m1(1,1,2,2),v1(1,1,2,2);i.Words({1});
    CASE(ADAM_OPTIMIZER,&a.tensor,&m.tensor,&v.tensor,&grad.tensor,&i.tensor,&o.tensor,&m1.tensor,&v1.tensor,.1f,.5f,.75f,.5f)
        o.data={.95f,1.95f,2.95f,3.95f};m1.data={.5f,.5f,.5f,.5f};v1.data={.25f,.25f,.25f,.25f};END({a.View(),m.View(),v.View(),grad.View(),i.View()},o,{&m1,&v1})
    TestTensor state(1,1,1,6),next(1,1,1,6),random(1,1,1,4);state.Words({0,0,0,0,0,0});next.Words({1,0,0,0,0,0});
    random.Words({0x6627e8d5,0xe169c58d,0xbc57ac4c,0x9b00dbd8});
    CASE(RANDOM_GENERATOR,&state.tensor,&random.tensor,&next.tensor,DML_RANDOM_GENERATOR_TYPE_PHILOX_4X32_10) END({state.View()},random,{&next})
#undef CASE
#undef END
}
