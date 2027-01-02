#pragma once
template <class Run> static void NetworkCases(Run &run) {
    TestTensor x(1, 2, 1, 1), w(1, 1, 1, 1), r(1, 1, 1, 1), y(2, 1, 1, 1);
    x.data = {1, -.5f};
    w.data = {.75f};
    r.data = {.25f};
    DML_ACTIVATION_TANH_OPERATOR_DESC th = {};
    DML_ACTIVATION_SIGMOID_OPERATOR_DESC sg = {};
    DML_OPERATOR_DESC acts[] = {
        {DML_OPERATOR_ACTIVATION_SIGMOID, &sg}, {DML_OPERATOR_ACTIVATION_TANH, &th}, {DML_OPERATOR_ACTIVATION_TANH, &th}};
    DML_RNN_OPERATOR_DESC rn = {&x.tensor, &w.tensor, &r.tensor, nullptr, nullptr,
                                nullptr,   &y.tensor, nullptr,   1,       acts + 1};
    y.data[0] = std::tanh(.75f);
    y.data[1] = std::tanh(-.375f + .25f * y.data[0]);
    run("RNN", DML_OPERATOR_RNN, &rn, {x.View(), w.View(), r.View()}, y);
    TestTensor xb(1, 3, 2, 2), wb(1, 1, 2, 2), rb(1, 1, 2, 2), yb(3, 1, 2, 2);
    xb.data={2,-1,0,3,-2,1,1,0,1,2,3,-2};wb.data={1,2,-1,1};rb.data={0,1,.5f,0};
    DML_ACTIVATION_RELU_OPERATOR_DESC rectifier{};
    DML_OPERATOR_DESC relu{DML_OPERATOR_ACTIVATION_RELU,&rectifier};
    DML_RNN_OPERATOR_DESC batch={&xb.tensor,&wb.tensor,&rb.tensor,nullptr,nullptr,nullptr,&yb.tensor,nullptr,1,&relu};
    for(UINT j=0;j<12;j+=2){
        float u=xb.data[j],v=xb.data[j+1];
        yb.data[j]=max(0.f,u+2*v+(j>=4?yb.data[j-3]:0));
        yb.data[j+1]=max(0.f,v-u+(j>=4?.5f*yb.data[j-4]:0));
    }
    run("RNN-batch-ReLU",DML_OPERATOR_RNN,&batch,{xb.View(),wb.View(),rb.View()},yb);
    TestTensor gw(1, 1, 3, 1), gr(1, 1, 3, 1), lw(1, 1, 4, 1), lr(1, 1, 4, 1);
    gw.data = {.25f, -.5f, 1};
    gr.data = {.25f, .5f, .75f};
    lw.data = {.25f, .5f, -.5f, 1};
    lr.data = {.25f, -.5f, .5f, .75f};
    auto sigmoid = [](float a) { return 1.f / (1.f + std::exp(-a)); };
    float h = 0, c = 0;
    for (UINT j = 0; j < 2; j++) {
        float a = x.data[j], z = sigmoid(.25f * (a + h)), reset = sigmoid(.5f * (h - a));
        y.data[j] = h = z * h + (1 - z) * std::tanh(a + reset * .75f * h);
    }
    DML_GRU_OPERATOR_DESC gru = {&x.tensor, &gw.tensor, &gr.tensor, nullptr, nullptr, nullptr, &y.tensor, nullptr, 2, acts};
    run("GRU", DML_OPERATOR_GRU, &gru, {x.View(), gw.View(), gr.View()}, y);
    h = 0;
    for (UINT j = 0; j < 2; j++) {
        float a = x.data[j], i = sigmoid(.25f * (a + h)), o = sigmoid(.5f * (a - h)), f = sigmoid(.5f * (h - a));
        c = f * c + i * std::tanh(a + .75f * h);
        y.data[j] = h = o * std::tanh(c);
    }
    DML_LSTM_OPERATOR_DESC lstm = {&x.tensor, &lw.tensor, &lr.tensor, nullptr, nullptr, nullptr, nullptr,
                                   nullptr,   &y.tensor,  nullptr,    nullptr, 3,       acts};
    run("LSTM", DML_OPERATOR_LSTM, &lstm, {x.View(), lw.View(), lr.View()}, y);
    TestTensor q(1, 1, 2, 2), k(1, 1, 2, 2), v(1, 1, 2, 2), o(1, 1, 2, 2);
    for (auto a : {&q, &k, &v, &o})
        a->Rank(3);
    q.data = {1, 0, 0, 1};
    k.data = {1, 0, 0, 1};
    v.data = {2, 4, 6, 8};
    auto att = [&](auto &p, DML_OPERATOR_TYPE type, const char *name) {
        p.QueryTensor = &q.tensor;
        p.KeyTensor = &k.tensor;
        p.ValueTensor = &v.tensor;
        p.OutputTensor = &o.tensor;
        p.Scale = .5f;
        float s = sigmoid(.5f);
        o.data = {6 - 4 * s, 6, 4, 4 + 4 * s};
        run(name, type, &p, {q.View(), k.View(), v.View()}, o);
    };
    DML_MULTIHEAD_ATTENTION_OPERATOR_DESC mha = {};
    mha.HeadCount = 2;
    att(mha, DML_OPERATOR_MULTIHEAD_ATTENTION, "Attention");
    DML_MULTIHEAD_ATTENTION1_OPERATOR_DESC mha1 = {};
    mha1.QueryHeadCount = mha1.KeyValueHeadCount = 2;
    att(mha1, DML_OPERATOR_MULTIHEAD_ATTENTION1, "Attention1");
    TestTensor a(1, 1, 2, 2), b(1, 1, 2, 2), s(1, 1, 1, 1), zp(1, 1, 1, 1), dest(1, 1, 1, 1), acc(1, 1, 1, 1);
    a.Bytes({1, 3, 5, 7});
    b.Bytes({2, 3, 4, 5});
    s.data = {.5f};
    zp.Bytes({1});
    dest.Bytes();
    acc.buf.DataType = DML_TENSOR_DATA_TYPE_INT32;
    UINT ones[] = {1, 1}, zero[] = {0, 0};
    DML_CONVOLUTION_INTEGER_OPERATOR_DESC ci = {&a.tensor, &zp.tensor, &b.tensor, &zp.tensor, &acc.tensor, 2, ones,
                                                ones,      zero,       zero,      1};
    acc.data = {40};
    run("ConvInteger", DML_OPERATOR_CONVOLUTION_INTEGER, &ci, {a.View(), zp.View(), b.View(), zp.View()}, acc);
    DML_QUANTIZED_LINEAR_CONVOLUTION_OPERATOR_DESC qc = {
        &a.tensor,  &s.tensor,    &zp.tensor, &b.tensor, &s.tensor, &zp.tensor, nullptr, &s.tensor,
        &zp.tensor, &dest.tensor, 2,          ones,      ones,      zero,       zero,    1};
    dest.data = {21};
    run("QConv", DML_OPERATOR_QUANTIZED_LINEAR_CONVOLUTION, &qc,
        {a.View(), s.View(), zp.View(), b.View(), s.View(), zp.View(), {}, s.View(), zp.View()}, dest);
    TestTensor grouped(1, 2, 2, 2), kernels(2, 1, 2, 2), fscale(1, 2, 1, 1), bias(1, 2, 1, 1), result(1, 2, 1, 1);
    TestTensor filterZero(1, 2, 1, 1);
    filterZero.Bytes({1, 1});
    grouped.Bytes({1, 3, 5, 7, 3, 3, 3, 3});
    kernels.Bytes({2, 3, 4, 5, 2, 2, 2, 2});
    fscale.data = {.5f, 1.f};
    result.Bytes();
    bias.Words({2, 3});
    bias.buf.DataType = DML_TENSOR_DATA_TYPE_INT32;
    DML_QUANTIZED_LINEAR_CONVOLUTION_OPERATOR_DESC group = {&grouped.tensor,
                                                            &s.tensor,
                                                            &zp.tensor,
                                                            &kernels.tensor,
                                                            &fscale.tensor,
                                                            &filterZero.tensor,
                                                            &bias.tensor,
                                                            &s.tensor,
                                                            &zp.tensor,
                                                            &result.tensor,
                                                            2,
                                                            ones,
                                                            ones,
                                                            zero,
                                                            zero,
                                                            2};
    result.data = {22, 12};
    run("QConv-groups-bias", DML_OPERATOR_QUANTIZED_LINEAR_CONVOLUTION, &group,
        {grouped.View(), s.View(), zp.View(), kernels.View(), fscale.View(), filterZero.View(), bias.View(), s.View(), zp.View()},
        result);
    TestTensor mat(1, 1, 2, 2);
    mat.buf.DataType = DML_TENSOR_DATA_TYPE_INT32;
    mat.data = {6, 8, 22, 32};
    DML_MATRIX_MULTIPLY_INTEGER_OPERATOR_DESC mm = {&a.tensor, &zp.tensor, &b.tensor, &zp.tensor, &mat.tensor};
    run("MatMulInteger", DML_OPERATOR_MATRIX_MULTIPLY_INTEGER, &mm, {a.View(), zp.View(), b.View(), zp.View()}, mat);
    mat.buf.DataType = DML_TENSOR_DATA_TYPE_FLOAT32;
    mat.data = {1.5f, 2, 5.5f, 8};
    DML_MATRIX_MULTIPLY_INTEGER_TO_FLOAT_OPERATOR_DESC mf = {&a.tensor, &s.tensor,  &zp.tensor, &b.tensor,
                                                             &s.tensor, &zp.tensor, nullptr,    &mat.tensor};
    run("MatMulIntegerToFloat", DML_OPERATOR_MATRIX_MULTIPLY_INTEGER_TO_FLOAT, &mf,
        {a.View(), s.View(), zp.View(), b.View(), s.View(), zp.View()}, mat);
    mat.Bytes();
    mat.data = {4, 5, 12, 17};
    DML_QUANTIZED_LINEAR_MATRIX_MULTIPLY_OPERATOR_DESC qm = {&a.tensor,  &s.tensor, &zp.tensor, &b.tensor,  &s.tensor,
                                                             &zp.tensor, &s.tensor, &zp.tensor, &mat.tensor};
    run("QMatMul", DML_OPERATOR_QUANTIZED_LINEAR_MATRIX_MULTIPLY, &qm,
        {a.View(), s.View(), zp.View(), b.View(), s.View(), zp.View(), s.View(), zp.View()}, mat);
}
