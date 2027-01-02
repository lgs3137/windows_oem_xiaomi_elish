#include <fstream>
#include <memory>
#include "tensorflow/lite/schema/schema_generated.h"
int main(){
 tflite::ModelT model; model.version=3;
 auto op=std::make_unique<tflite::OperatorCodeT>();op->builtin_code=tflite::BuiltinOperator_ADD;op->version=1;model.operator_codes.push_back(std::move(op));
 model.buffers.push_back(std::make_unique<tflite::BufferT>());
 auto zero=std::make_unique<tflite::BufferT>();zero->data=std::vector<uint8_t>(16,128);model.buffers.push_back(std::move(zero));
 auto graph=std::make_unique<tflite::SubGraphT>();graph->inputs={0};graph->outputs={4};
 for(int i=0;i<5;i++){
  auto t=std::make_unique<tflite::TensorT>();t->name="tensor"+std::to_string(i);t->shape={1,1,1,16};t->type=tflite::TensorType_UINT8;t->buffer=i==1?1:0;
  t->quantization=std::make_unique<tflite::QuantizationParametersT>();t->quantization->scale={1.0f};t->quantization->zero_point={128};
  graph->tensors.push_back(std::move(t));
 }
 for(int i=0;i<3;i++){
  auto n=std::make_unique<tflite::OperatorT>();n->opcode_index=0;n->inputs={i==0?0:i+1,1};n->outputs={i+2};
  tflite::AddOptionsT options;n->builtin_options.Set(std::move(options));graph->operators.push_back(std::move(n));
 }
 model.subgraphs.push_back(std::move(graph));flatbuffers::FlatBufferBuilder b;tflite::FinishModelBuffer(b,tflite::Model::Pack(b,&model));
 std::ofstream f(".port/quantized-add-identity.tflite",std::ios::binary);f.write((const char*)b.GetBufferPointer(),b.GetSize());return f?0:1;
}
