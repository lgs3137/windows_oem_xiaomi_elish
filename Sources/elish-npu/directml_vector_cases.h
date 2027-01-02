#pragma once
// Independent golden values evaluated in binary64 and rounded to FP32.
// The second set of normalization cases reduces a non-contiguous channel axis.
template<class Run> static void VectorCases(Run &run){
    TestTensor a(1,2,2,2),b(1,2,2,2),y(1,2,2,2),positive(1,2,2,2);
    a.data={-.875f,-.25f,.375f,.75f,-.625f,.125f,-.5f,.625f};
    b.data={.25f,.375f,.5f,.125f,.5f,1.25f,1.5f,2.f};
    for(UINT i=0;i<8;i++)positive.data[i]=2+a.data[i];
    TestTensor flat(1,1,1,8),flatY(1,1,1,8);
    flat.data=a.data;
    UINT channel=1;
    { DML_ELEMENT_WISE_IDENTITY_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-0.875f,-0.25f,0.375f,0.75f,-0.625f,0.125f,-0.5f,0.625f};
      run("ELEMENT_WISE_IDENTITY",DML_OPERATOR_ELEMENT_WISE_IDENTITY,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_ABS_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={0.875f,0.25f,0.375f,0.75f,0.625f,0.125f,0.5f,0.625f};
      run("ELEMENT_WISE_ABS",DML_OPERATOR_ELEMENT_WISE_ABS,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_ACOS_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={2.6362321f,1.8234766f,1.1863996f,0.72273425f,2.2459279f,1.4454685f,2.0943951f,0.89566479f};
      run("ELEMENT_WISE_ACOS",DML_OPERATOR_ELEMENT_WISE_ACOS,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_ADD_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={-0.625f,0.125f,0.875f,0.875f,-0.125f,1.375f,1.0f,2.625f};
      run("ELEMENT_WISE_ADD",DML_OPERATOR_ELEMENT_WISE_ADD,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_ASIN_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-1.0654358f,-0.25268026f,0.38439677f,0.84806208f,-0.67513153f,0.12532783f,-0.52359878f,0.67513153f};
      run("ELEMENT_WISE_ASIN",DML_OPERATOR_ELEMENT_WISE_ASIN,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_ATAN_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-0.71883f,-0.24497866f,0.35877067f,0.64350111f,-0.55859932f,0.12435499f,-0.46364761f,0.55859932f};
      run("ELEMENT_WISE_ATAN",DML_OPERATOR_ELEMENT_WISE_ATAN,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_CEIL_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={0.0f,0.0f,1.0f,1.0f,0.0f,1.0f,0.0f,1.0f};
      run("ELEMENT_WISE_CEIL",DML_OPERATOR_ELEMENT_WISE_CEIL,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_CLIP_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr,-0.375f,0.5f};
      y.data={-0.375f,-0.25f,0.375f,0.5f,-0.375f,0.125f,-0.375f,0.5f};
      run("ELEMENT_WISE_CLIP",DML_OPERATOR_ELEMENT_WISE_CLIP,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_COS_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={0.64099686f,0.96891242f,0.93050762f,0.73168887f,0.81096312f,0.99219767f,0.87758256f,0.81096312f};
      run("ELEMENT_WISE_COS",DML_OPERATOR_ELEMENT_WISE_COS,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_DIVIDE_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={-3.5f,-0.66666667f,0.75f,6.0f,-1.25f,0.1f,-0.33333333f,0.3125f};
      run("ELEMENT_WISE_DIVIDE",DML_OPERATOR_ELEMENT_WISE_DIVIDE,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_EXP_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={0.41686202f,0.77880078f,1.4549914f,2.117f,0.53526143f,1.1331485f,0.60653066f,1.868246f};
      run("ELEMENT_WISE_EXP",DML_OPERATOR_ELEMENT_WISE_EXP,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_FLOOR_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-1.0f,-1.0f,0.0f,0.0f,-1.0f,0.0f,-1.0f,0.0f};
      run("ELEMENT_WISE_FLOOR",DML_OPERATOR_ELEMENT_WISE_FLOOR,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_LOG_OPERATOR_DESC op={&positive.tensor,&y.tensor,nullptr};
      y.data={0.11778304f,0.55961579f,0.86499744f,1.0116009f,0.31845373f,0.7537718f,0.40546511f,0.9650809f};
      run("ELEMENT_WISE_LOG",DML_OPERATOR_ELEMENT_WISE_LOG,&op,{positive.View()},y); }
    { DML_ELEMENT_WISE_MAX_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={0.25f,0.375f,0.5f,0.75f,0.5f,1.25f,1.5f,2.0f};
      run("ELEMENT_WISE_MAX",DML_OPERATOR_ELEMENT_WISE_MAX,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_MEAN_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={-0.3125f,0.0625f,0.4375f,0.4375f,-0.0625f,0.6875f,0.5f,1.3125f};
      run("ELEMENT_WISE_MEAN",DML_OPERATOR_ELEMENT_WISE_MEAN,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_MIN_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={-0.875f,-0.25f,0.375f,0.125f,-0.625f,0.125f,-0.5f,0.625f};
      run("ELEMENT_WISE_MIN",DML_OPERATOR_ELEMENT_WISE_MIN,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_MULTIPLY_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={-0.21875f,-0.09375f,0.1875f,0.09375f,-0.3125f,0.15625f,-0.75f,1.25f};
      run("ELEMENT_WISE_MULTIPLY",DML_OPERATOR_ELEMENT_WISE_MULTIPLY,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_POW_OPERATOR_DESC op={&positive.tensor,&b.tensor,&y.tensor,nullptr};
      y.data={1.0298836f,1.2335003f,1.5411035f,1.1347928f,1.1726039f,2.5656574f,1.8371173f,6.890625f};
      run("ELEMENT_WISE_POW",DML_OPERATOR_ELEMENT_WISE_POW,&op,{positive.View(),b.View()},y); }
    { DML_ELEMENT_WISE_CONSTANT_POW_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr,2.0f};
      y.data={0.765625f,0.0625f,0.140625f,0.5625f,0.390625f,0.015625f,0.25f,0.390625f};
      run("ELEMENT_WISE_CONSTANT_POW",DML_OPERATOR_ELEMENT_WISE_CONSTANT_POW,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_RECIP_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-1.1428571f,-4.0f,2.6666667f,1.3333333f,-1.6f,8.0f,-2.0f,1.6f};
      run("ELEMENT_WISE_RECIP",DML_OPERATOR_ELEMENT_WISE_RECIP,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_SIN_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-0.7675435f,-0.24740396f,0.36627253f,0.68163876f,-0.58509727f,0.12467473f,-0.47942554f,0.58509727f};
      run("ELEMENT_WISE_SIN",DML_OPERATOR_ELEMENT_WISE_SIN,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_SQRT_OPERATOR_DESC op={&positive.tensor,&y.tensor,nullptr};
      y.data={1.0606602f,1.3228757f,1.5411035f,1.6583124f,1.1726039f,1.457738f,1.2247449f,1.6201852f};
      run("ELEMENT_WISE_SQRT",DML_OPERATOR_ELEMENT_WISE_SQRT,&op,{positive.View()},y); }
    { DML_ELEMENT_WISE_SUBTRACT_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={-1.125f,-0.625f,-0.125f,0.625f,-1.125f,-1.125f,-2.0f,-1.375f};
      run("ELEMENT_WISE_SUBTRACT",DML_OPERATOR_ELEMENT_WISE_SUBTRACT,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_TAN_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-1.1974216f,-0.25534192f,0.39362658f,0.93159646f,-0.72148444f,0.12565514f,-0.54630249f,0.72148444f};
      run("ELEMENT_WISE_TAN",DML_OPERATOR_ELEMENT_WISE_TAN,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_THRESHOLD_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr,-0.375f};
      y.data={-0.375f,-0.25f,0.375f,0.75f,-0.375f,0.125f,-0.375f,0.625f};
      run("ELEMENT_WISE_THRESHOLD",DML_OPERATOR_ELEMENT_WISE_THRESHOLD,&op,{a.View()},y); }
    { DML_ACTIVATION_ELU_OPERATOR_DESC op={&a.tensor,&y.tensor,0.25f};
      y.data={-0.1457845f,-0.055299804f,0.375f,0.75f,-0.11618464f,0.125f,-0.098367335f,0.625f};
      run("ACTIVATION_ELU",DML_OPERATOR_ACTIVATION_ELU,&op,{a.View()},y); }
    { DML_ACTIVATION_HARDMAX_OPERATOR_DESC op={&flat.tensor,&flatY.tensor};
      flatY.data={0.0f,0.0f,0.0f,1.0f,0.0f,0.0f,0.0f,0.0f};
      run("ACTIVATION_HARDMAX",DML_OPERATOR_ACTIVATION_HARDMAX,&op,{flat.View()},flatY); }
    { DML_ACTIVATION_HARD_SIGMOID_OPERATOR_DESC op={&a.tensor,&y.tensor,0.25f,0.5f};
      y.data={0.28125f,0.4375f,0.59375f,0.6875f,0.34375f,0.53125f,0.375f,0.65625f};
      run("ACTIVATION_HARD_SIGMOID",DML_OPERATOR_ACTIVATION_HARD_SIGMOID,&op,{a.View()},y); }
    { DML_ACTIVATION_IDENTITY_OPERATOR_DESC op={&a.tensor,&y.tensor};
      y.data={-0.875f,-0.25f,0.375f,0.75f,-0.625f,0.125f,-0.5f,0.625f};
      run("ACTIVATION_IDENTITY",DML_OPERATOR_ACTIVATION_IDENTITY,&op,{a.View()},y); }
    { DML_ACTIVATION_LEAKY_RELU_OPERATOR_DESC op={&a.tensor,&y.tensor,0.25f};
      y.data={-0.21875f,-0.0625f,0.375f,0.75f,-0.15625f,0.125f,-0.125f,0.625f};
      run("ACTIVATION_LEAKY_RELU",DML_OPERATOR_ACTIVATION_LEAKY_RELU,&op,{a.View()},y); }
    { DML_ACTIVATION_LINEAR_OPERATOR_DESC op={&a.tensor,&y.tensor,0.25f,0.5f};
      y.data={0.28125f,0.4375f,0.59375f,0.6875f,0.34375f,0.53125f,0.375f,0.65625f};
      run("ACTIVATION_LINEAR",DML_OPERATOR_ACTIVATION_LINEAR,&op,{a.View()},y); }
    { DML_ACTIVATION_LOG_SOFTMAX_OPERATOR_DESC op={&flat.tensor,&flatY.tensor};
      flatY.data={-3.0622686f,-2.4372686f,-1.8122686f,-1.4372686f,-2.8122686f,-2.0622686f,-2.6872686f,-1.5622686f};
      run("ACTIVATION_LOG_SOFTMAX",DML_OPERATOR_ACTIVATION_LOG_SOFTMAX,&op,{flat.View()},flatY); }
    { DML_ACTIVATION_PARAMETERIZED_RELU_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={-0.21875f,-0.09375f,0.375f,0.75f,-0.3125f,0.125f,-0.75f,0.625f};
      run("ACTIVATION_PARAMETERIZED_RELU",DML_OPERATOR_ACTIVATION_PARAMETERIZED_RELU,&op,{a.View(),b.View()},y); }
    { DML_ACTIVATION_PARAMETRIC_SOFTPLUS_OPERATOR_DESC op={&a.tensor,&y.tensor,0.25f,0.5f};
      y.data={0.12453364f,0.15814976f,0.19782132f,0.22453082f,0.13726372f,0.18122135f,0.14398485f,0.21538872f};
      run("ACTIVATION_PARAMETRIC_SOFTPLUS",DML_OPERATOR_ACTIVATION_PARAMETRIC_SOFTPLUS,&op,{a.View()},y); }
    { DML_ACTIVATION_RELU_OPERATOR_DESC op={&a.tensor,&y.tensor};
      y.data={0.0f,0.0f,0.375f,0.75f,0.0f,0.125f,0.0f,0.625f};
      run("ACTIVATION_RELU",DML_OPERATOR_ACTIVATION_RELU,&op,{a.View()},y); }
    { DML_ACTIVATION_SCALED_ELU_OPERATOR_DESC op={&a.tensor,&y.tensor,0.25f,1.25f};
      y.data={-0.18223062f,-0.069124755f,0.46875f,0.9375f,-0.1452308f,0.15625f,-0.12295917f,0.78125f};
      run("ACTIVATION_SCALED_ELU",DML_OPERATOR_ACTIVATION_SCALED_ELU,&op,{a.View()},y); }
    { DML_ACTIVATION_SCALED_TANH_OPERATOR_DESC op={&a.tensor,&y.tensor,0.25f,0.5f};
      y.data={-0.10289251f,-0.03108825f,0.0463333f,0.08958935f,-0.075677432f,0.015604687f,-0.061229666f,0.075677432f};
      run("ACTIVATION_SCALED_TANH",DML_OPERATOR_ACTIVATION_SCALED_TANH,&op,{a.View()},y); }
    { DML_ACTIVATION_SIGMOID_OPERATOR_DESC op={&a.tensor,&y.tensor};
      y.data={0.29421497f,0.4378235f,0.5926666f,0.6791787f,0.34864514f,0.53120937f,0.37754067f,0.65135486f};
      run("ACTIVATION_SIGMOID",DML_OPERATOR_ACTIVATION_SIGMOID,&op,{a.View()},y); }
    { DML_ACTIVATION_SOFTMAX_OPERATOR_DESC op={&flat.tensor,&flatY.tensor};
      flatY.data={0.046781447f,0.087399248f,0.16328329f,0.23757579f,0.060068566f,0.12716516f,0.068066603f,0.2096599f};
      run("ACTIVATION_SOFTMAX",DML_OPERATOR_ACTIVATION_SOFTMAX,&op,{flat.View()},flatY); }
    { DML_ACTIVATION_SOFTPLUS_OPERATOR_DESC op={&a.tensor,&y.tensor,2.0f};
      y.data={0.080112075f,0.23703849f,0.5684355f,0.85070664f,0.12596454f,0.41296971f,0.15663084f,0.75096454f};
      run("ACTIVATION_SOFTPLUS",DML_OPERATOR_ACTIVATION_SOFTPLUS,&op,{a.View()},y); }
    { DML_ACTIVATION_SOFTSIGN_OPERATOR_DESC op={&a.tensor,&y.tensor};
      y.data={-0.46666667f,-0.2f,0.27272727f,0.42857143f,-0.38461538f,0.11111111f,-0.33333333f,0.38461538f};
      run("ACTIVATION_SOFTSIGN",DML_OPERATOR_ACTIVATION_SOFTSIGN,&op,{a.View()},y); }
    { DML_ACTIVATION_TANH_OPERATOR_DESC op={&a.tensor,&y.tensor};
      y.data={-0.7039056f,-0.24491866f,0.3583574f,0.63514895f,-0.55459972f,0.124353f,-0.46211716f,0.55459972f};
      run("ACTIVATION_TANH",DML_OPERATOR_ACTIVATION_TANH,&op,{a.View()},y); }
    { DML_ACTIVATION_THRESHOLDED_RELU_OPERATOR_DESC op={&a.tensor,&y.tensor,0.25f};
      y.data={0.0f,0.0f,0.375f,0.75f,0.0f,0.0f,0.0f,0.625f};
      run("ACTIVATION_THRESHOLDED_RELU",DML_OPERATOR_ACTIVATION_THRESHOLDED_RELU,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_SIGN_OPERATOR_DESC op={&a.tensor,&y.tensor};
      y.data={-1.0f,-1.0f,1.0f,1.0f,-1.0f,1.0f,-1.0f,1.0f};
      run("ELEMENT_WISE_SIGN",DML_OPERATOR_ELEMENT_WISE_SIGN,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_ERF_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-0.78407506f,-0.27632639f,0.40411691f,0.71115563f,-0.62324088f,0.1403162f,-0.52049988f,0.62324088f};
      run("ELEMENT_WISE_ERF",DML_OPERATOR_ELEMENT_WISE_ERF,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_SINH_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-0.99100664f,-0.25261232f,0.38385107f,0.82231673f,-0.66649226f,0.12532578f,-0.52109531f,0.66649226f};
      run("ELEMENT_WISE_SINH",DML_OPERATOR_ELEMENT_WISE_SINH,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_COSH_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={1.4078687f,1.0314131f,1.0711403f,1.2946833f,1.2017537f,1.0078227f,1.127626f,1.2017537f};
      run("ELEMENT_WISE_COSH",DML_OPERATOR_ELEMENT_WISE_COSH,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_TANH_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-0.7039056f,-0.24491866f,0.3583574f,0.63514895f,-0.55459972f,0.124353f,-0.46211716f,0.55459972f};
      run("ELEMENT_WISE_TANH",DML_OPERATOR_ELEMENT_WISE_TANH,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_ASINH_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-0.79016873f,-0.24746646f,0.3667246f,0.69314718f,-0.59014369f,0.12467675f,-0.48121183f,0.59014369f};
      run("ELEMENT_WISE_ASINH",DML_OPERATOR_ELEMENT_WISE_ASINH,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_ACOSH_OPERATOR_DESC op={&positive.tensor,&y.tensor,nullptr};
      y.data={0.49493292f,1.1588104f,1.5105478f,1.669919f,0.84101932f,1.3862944f,0.96242365f,1.6197963f};
      run("ELEMENT_WISE_ACOSH",DML_OPERATOR_ELEMENT_WISE_ACOSH,&op,{positive.View()},y); }
    { DML_ELEMENT_WISE_ATANH_OPERATOR_DESC op={&a.tensor,&y.tensor,nullptr};
      y.data={-1.3540251f,-0.25541281f,0.39422868f,0.97295507f,-0.73316853f,0.12565721f,-0.54930614f,0.73316853f};
      run("ELEMENT_WISE_ATANH",DML_OPERATOR_ELEMENT_WISE_ATANH,&op,{a.View()},y); }
    { DML_ACTIVATION_SHRINK_OPERATOR_DESC op={&a.tensor,&y.tensor,0.125f,0.375f};
      y.data={-0.75f,0.0f,0.0f,0.625f,-0.5f,0.0f,-0.375f,0.5f};
      run("ACTIVATION_SHRINK",DML_OPERATOR_ACTIVATION_SHRINK,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_ROUND_OPERATOR_DESC op={&a.tensor,&y.tensor,DML_ROUNDING_MODE_HALVES_TO_NEAREST_EVEN};
      y.data={-1.0f,0.0f,0.0f,1.0f,-1.0f,0.0f,0.0f,1.0f};
      run("ELEMENT_WISE_ROUND",DML_OPERATOR_ELEMENT_WISE_ROUND,&op,{a.View()},y); }
    { DML_ELEMENT_WISE_MODULUS_TRUNCATE_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={-0.125f,-0.25f,0.375f,0.0f,-0.125f,0.125f,-0.5f,0.625f};
      run("ELEMENT_WISE_MODULUS_TRUNCATE",DML_OPERATOR_ELEMENT_WISE_MODULUS_TRUNCATE,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_MODULUS_FLOOR_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={0.125f,0.125f,0.375f,0.0f,0.375f,0.125f,1.0f,0.625f};
      run("ELEMENT_WISE_MODULUS_FLOOR",DML_OPERATOR_ELEMENT_WISE_MODULUS_FLOOR,&op,{a.View(),b.View()},y); }
    { DML_ACTIVATION_CELU_OPERATOR_DESC op={&a.tensor,&y.tensor,0.25f};
      y.data={-0.24245065f,-0.15803014f,0.375f,0.75f,-0.22947875f,0.125f,-0.21616618f,0.625f};
      run("ACTIVATION_CELU",DML_OPERATOR_ACTIVATION_CELU,&op,{a.View()},y); }
    { DML_ACTIVATION_RELU_GRAD_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={0.0f,0.0f,0.5f,0.125f,0.0f,1.25f,0.0f,2.0f};
      run("ACTIVATION_RELU_GRAD",DML_OPERATOR_ACTIVATION_RELU_GRAD,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_ATAN_YX_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={-1.2924967f,-0.5880026f,0.64350111f,1.4056476f,-0.89605538f,0.099668652f,-0.32175055f,0.30288487f};
      run("ELEMENT_WISE_ATAN_YX",DML_OPERATOR_ELEMENT_WISE_ATAN_YX,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_CLIP_GRAD_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor,-0.375f,0.5f};
      y.data={0.0f,0.375f,0.5f,0.0f,0.0f,1.25f,0.0f,0.0f};
      run("ELEMENT_WISE_CLIP_GRAD",DML_OPERATOR_ELEMENT_WISE_CLIP_GRAD,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_DIFFERENCE_SQUARE_OPERATOR_DESC op={&a.tensor,&b.tensor,&y.tensor};
      y.data={1.265625f,0.390625f,0.015625f,0.390625f,1.265625f,1.265625f,4.0f,1.890625f};
      run("ELEMENT_WISE_DIFFERENCE_SQUARE",DML_OPERATOR_ELEMENT_WISE_DIFFERENCE_SQUARE,&op,{a.View(),b.View()},y); }
    { DML_ELEMENT_WISE_NEGATE_OPERATOR_DESC op={&a.tensor,&y.tensor};
      y.data={0.875f,0.25f,-0.375f,-0.75f,0.625f,-0.125f,0.5f,-0.625f};
      run("ELEMENT_WISE_NEGATE",DML_OPERATOR_ELEMENT_WISE_NEGATE,&op,{a.View()},y); }
    { DML_ACTIVATION_GELU_OPERATOR_DESC op={&a.tensor,&y.tensor};
      y.data={-0.16693858f,-0.10032342f,0.24231366f,0.58002949f,-0.16624096f,0.068717278f,-0.15426877f,0.45875904f};
      run("ACTIVATION_GELU",DML_OPERATOR_ACTIVATION_GELU,&op,{a.View()},y); }
    { DML_ACTIVATION_SOFTMAX1_OPERATOR_DESC op={&a.tensor,&y.tensor,1,&channel};
      y.data={0.4378235f,0.4073334f,0.70578503f,0.53120937f,0.5621765f,0.5926666f,0.29421497f,0.46879063f};
      run("ACTIVATION_SOFTMAX1",DML_OPERATOR_ACTIVATION_SOFTMAX1,&op,{a.View()},y); }
    { DML_ACTIVATION_LOG_SOFTMAX1_OPERATOR_DESC op={&a.tensor,&y.tensor,1,&channel};
      y.data={-0.82593942f,-0.89812326f,-0.34844458f,-0.63259904f,-0.57593942f,-0.52312326f,-1.2234446f,-0.75759904f};
      run("ACTIVATION_LOG_SOFTMAX1",DML_OPERATOR_ACTIVATION_LOG_SOFTMAX1,&op,{a.View()},y); }
    { DML_ACTIVATION_HARDMAX1_OPERATOR_DESC op={&a.tensor,&y.tensor,1,&channel};
      y.data={0.0f,0.0f,1.0f,1.0f,1.0f,1.0f,0.0f,0.0f};
      run("ACTIVATION_HARDMAX1",DML_OPERATOR_ACTIVATION_HARDMAX1,&op,{a.View()},y); }
    { DML_ACTIVATION_SWISH_OPERATOR_DESC op={&a.tensor,&y.tensor,1.5f};
      y.data={-0.1855602f,-0.10183335f,0.23888655f,0.56618624f,-0.1758785f,0.068342269f,-0.16041065f,0.4491215f};
      run("ACTIVATION_SWISH",DML_OPERATOR_ACTIVATION_SWISH,&op,{a.View()},y); }
    { DML_ACTIVATION_HARD_SWISH_OPERATOR_DESC op={&a.tensor,&y.tensor,0.25f,0.5f};
      y.data={-0.24609375f,-0.109375f,0.22265625f,0.515625f,-0.21484375f,0.06640625f,-0.1875f,0.41015625f};
      run("ACTIVATION_HARD_SWISH",DML_OPERATOR_ACTIVATION_HARD_SWISH,&op,{a.View()},y); }
    TestTensor longA(1,1,1,4103),longB(1,1,1,4103),longY(1,1,1,4103);
    UINT strides[]={0,0,0,0};longB.buf.Strides=strides;longB.buf.TotalTensorSizeInBytes=4;longB.data[0]=-3;
    for(UINT i=0;i<4103;i++){longA.data[i]=float(i);longY.data[i]=float(i)-3;}
    DML_ELEMENT_WISE_ADD_OPERATOR_DESC add={&longA.tensor,&longB.tensor,&longY.tensor};
    run("Add-broadcast-tail",DML_OPERATOR_ELEMENT_WISE_ADD,&add,{longA.View(),longB.View()},longY);
    DML_SCALE_BIAS sb={-2,1};DML_ELEMENT_WISE_ABS_OPERATOR_DESC absOp={&a.tensor,&y.tensor,&sb};
    for(UINT i=0;i<8;i++)y.data[i]=std::fabs(1-2*a.data[i]);
    run("Abs-scale-bias",DML_OPERATOR_ELEMENT_WISE_ABS,&absOp,{a.View()},y);
}
