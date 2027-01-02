#pragma once
#include "directml_execute.h"
#include "skel/vector_abi.h"
#include <cmath>
#include <array>
#include <span>
#include <vector>
#include <wrl/client.h>
#include <directml.h>

namespace elish {
using Microsoft::WRL::ComPtr;


// The public DML descriptor is consumed synchronously. Only packed 32-bit
// buffers and a pointer-free configuration reach the private WDDM command.
template<class Transport> struct VectorKernels {
    std::vector<float> packed[3];
    std::vector<UINT> destination;
    Buffer original{};
    UINT arity=0;
    ELISH_VECTOR_CONFIG config{};
    HRESULT Run(ID3D12Device *dev,IDMLDevice *ml,const DML_OPERATOR_DESC &desc,
                    std::span<const Buffer> inputs,std::span<const Buffer> outputs){
        const DML_TENSOR_DESC *t[3]{};
        const DML_SCALE_BIAS *sb=nullptr;
        float params[4]={1,0,0,0};
        switch(desc.Type){
#define V(code,type,x,y,z,scale,a,b) \
        case DML_OPERATOR_##type: { \
            auto p=static_cast<const DML_##type##_OPERATOR_DESC*>(desc.Desc); \
            t[0]=x;t[1]=y;t[2]=z;sb=scale;params[2]=float(a);params[3]=float(b);config.fn=V_##code;break; }
#include "skel/vector_ops.inc"
#undef V
        default:return DXGI_ERROR_UNSUPPORTED;
        }
        const UINT fn=config.fn;
        const bool fill=fn==V_FILL_VALUE_CONSTANT || fn==V_FILL_VALUE_SEQUENCE;
        const bool mv=fn>=V_MEAN_VARIANCE_NORMALIZATION && fn<=V_MEAN_VARIANCE_NORMALIZATION2;
        if((fn==V_CLIP1 && static_cast<const DML_ELEMENT_WISE_CLIP1_OPERATOR_DESC*>(desc.Desc)->MinMaxDataType!=DML_TENSOR_DATA_TYPE_FLOAT32) ||
           (fn==V_CLIP_GRAD1 && static_cast<const DML_ELEMENT_WISE_CLIP_GRAD1_OPERATOR_DESC*>(desc.Desc)->MinMaxDataType!=DML_TENSOR_DATA_TYPE_FLOAT32) ||
           (fn==V_FILL_VALUE_CONSTANT && static_cast<const DML_FILL_VALUE_CONSTANT_OPERATOR_DESC*>(desc.Desc)->ValueDataType!=DML_TENSOR_DATA_TYPE_FLOAT32) ||
           (fn==V_FILL_VALUE_SEQUENCE && static_cast<const DML_FILL_VALUE_SEQUENCE_OPERATOR_DESC*>(desc.Desc)->ValueDataType!=DML_TENSOR_DATA_TYPE_FLOAT32) ||
           (fn==V_ADD1 && static_cast<const DML_ELEMENT_WISE_ADD1_OPERATOR_DESC*>(desc.Desc)->FusedActivation))return DXGI_ERROR_UNSUPPORTED;
        if(sb){params[0]=sb->Scale;params[1]=sb->Bias;}
        UINT bytes[3]={4,4,4};
        DML_TENSOR_DATA_TYPE inputType=DML_TENSOR_DATA_TYPE_FLOAT32,outputType=inputType;
        if(fn>=V_BIT_AND && fn<=V_BIT_SHIFT_RIGHT){
            inputType=outputType=DML_TENSOR_DATA_TYPE_UINT32;
        }else if(fn>=V_LOGICAL_AND && fn<=V_IS_INFINITY){
            outputType=DML_TENSOR_DATA_TYPE_UINT8;bytes[2]=1;
            if(fn<=V_LOGICAL_XOR){inputType=outputType;bytes[0]=bytes[1]=1;}
        }
        for(float v:params)if(!std::isfinite(v))return E_INVALIDARG;
        memcpy(config.params,params,sizeof params);
        arity=fill?0:t[1]?2:1;
        if(mv && inputs.size()==3 && !inputs[1].data && !inputs[1].bytes && !inputs[2].data && !inputs[2].bytes)inputs=inputs.first(1);
        if(inputs.size()!=arity || outputs.size()!=1 || outputs[0].owned)return E_INVALIDARG;
        original=outputs[0];
        ComPtr<ID3D12Device> parent;
        HRESULT hr=ml->GetParentDevice(IID_PPV_ARGS(&parent));
        if(FAILED(hr) || parent.Get()!=dev)return E_INVALIDARG;
        const DML_BUFFER_TENSOR_DESC *buf[3]{};
        UINT strides[3][8]{};
        for(UINT i=0;i<3;i++){
            if(i==1 && arity!=2)continue;
            auto &view=i==2 || fill?original:inputs[i];
            if(!t[i] || t[i]->Type!=DML_TENSOR_TYPE_BUFFER || !t[i]->Desc || !view.data || view.owned)return E_INVALIDARG;
            auto b=buf[i]=static_cast<const DML_BUFFER_TENSOR_DESC*>(t[i]->Desc);
            if(i==2 && fn==V_BIT_COUNT && b->DataType==DML_TENSOR_DATA_TYPE_UINT8){bytes[2]=1;outputType=b->DataType;}
            if(b->DataType!=(i==2?outputType:inputType) || b->Flags!=DML_TENSOR_FLAG_NONE ||
               !b->DimensionCount || b->DimensionCount>8 || !b->Sizes)return DXGI_ERROR_UNSUPPORTED;
            if(b->DimensionCount!=buf[0]->DimensionCount || view.bytes<b->TotalTensorSizeInBytes ||
               b->TotalTensorSizeInBytes>4194304 || (b->TotalTensorSizeInBytes&3))return E_INVALIDARG;
            UINT64 count=1,end=1;
            for(int j=int(b->DimensionCount)-1;j>=0;--j){
                UINT size=b->Sizes[j];if(!size || size!=buf[0]->Sizes[j])return E_INVALIDARG;
                UINT stride=strides[i][j]=b->Strides?b->Strides[j]:(UINT)count;
                if(i==2 && size!=1 && stride!=count)return DXGI_ERROR_UNSUPPORTED;
                count*=size;if(count>1048576)return DXGI_ERROR_UNSUPPORTED;
                end+=UINT64(size-1)*stride;if(end>b->TotalTensorSizeInBytes/bytes[i])return E_INVALIDARG;
            }
            config.count=(UINT)count;
        }
        UINT rank=buf[0]->DimensionCount,mask=0;
        auto axes=[&](auto p){
            if(!p->Axes || !p->AxisCount || p->AxisCount>rank)return false;
            for(UINT j=0;j<p->AxisCount;j++){
                UINT v=p->Axes[j];if(v>=rank || (mask&(1u<<v)))return false;
                mask|=1u<<v;
            }
            return true;
        };
        auto axis=[&](UINT v){if(v>=rank)return false;mask=1u<<v;return true;};
        auto plain=[](auto p){return !p->ScaleTensor && !p->BiasTensor && !p->FusedActivation;};
        switch(config.fn){
        case V_CUMULATIVE_SUMMATION:if(!axis(static_cast<const DML_CUMULATIVE_SUMMATION_OPERATOR_DESC*>(desc.Desc)->Axis))return E_INVALIDARG;break;
        case V_CUMULATIVE_PRODUCT:if(!axis(static_cast<const DML_CUMULATIVE_PRODUCT_OPERATOR_DESC*>(desc.Desc)->Axis))return E_INVALIDARG;break;
        case V_LP_NORMALIZATION:{
            auto p=static_cast<const DML_LP_NORMALIZATION_OPERATOR_DESC*>(desc.Desc);
            if(!axis(p->Axis) || (p->P!=1 && p->P!=2))return DXGI_ERROR_UNSUPPORTED;
            break;}
        case V_MEAN_VARIANCE_NORMALIZATION:{
            auto p=static_cast<const DML_MEAN_VARIANCE_NORMALIZATION_OPERATOR_DESC*>(desc.Desc);
            if(rank!=4 || !plain(p))return DXGI_ERROR_UNSUPPORTED;
            mask=p->CrossChannel?14:12;break;}
        case V_MEAN_VARIANCE_NORMALIZATION1:{
            auto p=static_cast<const DML_MEAN_VARIANCE_NORMALIZATION1_OPERATOR_DESC*>(desc.Desc);
            if(!axes(p) || !plain(p))return DXGI_ERROR_UNSUPPORTED;break;}
        case V_MEAN_VARIANCE_NORMALIZATION2:{
            auto p=static_cast<const DML_MEAN_VARIANCE_NORMALIZATION2_OPERATOR_DESC*>(desc.Desc);
            if(!axes(p) || !p->UseMean || !plain(p))return DXGI_ERROR_UNSUPPORTED;break;}
        case V_A_SOFTMAX1:if(!axes(static_cast<const DML_ACTIVATION_SOFTMAX1_OPERATOR_DESC*>(desc.Desc)))return E_INVALIDARG;break;
        case V_A_LOG_SOFTMAX1:if(!axes(static_cast<const DML_ACTIVATION_LOG_SOFTMAX1_OPERATOR_DESC*>(desc.Desc)))return E_INVALIDARG;break;
        case V_A_HARDMAX1:if(!axes(static_cast<const DML_ACTIVATION_HARDMAX1_OPERATOR_DESC*>(desc.Desc)))return E_INVALIDARG;break;
        case V_A_SOFTMAX:case V_A_LOG_SOFTMAX:case V_A_HARDMAX:mask=1u<<(rank-1);break;
        }
        config.group=1;
        for(UINT j=0;j<rank;j++)if(mask&(1u<<j))config.group*=buf[0]->Sizes[j];
        if((mv || fn==V_LP_NORMALIZATION) && params[2]<0)return E_INVALIDARG;
        if((fn==V_CUMULATIVE_SUMMATION || fn==V_CUMULATIVE_PRODUCT) && params[2]!=0 && params[2]!=1)return E_INVALIDARG;
        if(config.group>ELISH_LANES)return DXGI_ERROR_UNSUPPORTED;
        Transport queue;
        if(FAILED(hr=queue.Open(dev->GetAdapterLuid())))return hr;
        for(auto &v:packed)v.resize(config.count);
        destination.resize(config.count);
        for(UINT k=0;k<config.count;k++){
            UINT inner=k%config.group,outer=k/config.group,offset[3]={};
            for(int j=int(rank)-1;j>=0;--j){
                UINT &index=(mask&(1u<<j))?inner:outer;
                UINT size=buf[0]->Sizes[j],pos=index%size;index/=size;
                for(UINT i=0;i<3;i++)offset[i]+=pos*strides[i][j];
            }
            if(fill)packed[0][k]=float(k);
            for(UINT i=0;i<arity;i++)memcpy(&packed[i][k],(BYTE*)inputs[i].data+bytes[i]*offset[i],bytes[i]);
            destination[k]=offset[2];
        }
        for(UINT at=0;at<config.count;){
            auto tile=config;tile.count=min(config.count-at,ELISH_LANES/config.group*config.group);
            hr=queue.Execute(tile,packed[0].data()+at,arity==2?packed[1].data()+at:nullptr,std::span<float>(packed[2]).subspan(at,tile.count));
            if(FAILED(hr))return hr;
            at+=tile.count;
        }
        // Commit user output only after the last tile has completed.
        for(UINT k=0;k<config.count;k++)memcpy((BYTE*)original.data+bytes[2]*destination[k],&packed[2][k],bytes[2]);
        return S_OK;
    }
};
}
