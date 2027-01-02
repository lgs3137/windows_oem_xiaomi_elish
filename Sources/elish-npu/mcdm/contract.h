#pragma once
// The DSP kernel multiplies 64x256 by 256x128. Lower convolution directly
// into a tile without allocating an expanded image. Sum reductions and
// averaging use a column of ones. Unused rows and tails are zero padded.
struct Tile {
    float left[64][256],right[256][128];
    double sum[64][128];
    UINT valid[64];
};
// Flipping the magnitude bits of negative FP32 values puts the key in
// signed integer order. The transform is its own inverse, including -0.
static UINT OrderKey(UINT bits){return bits&0x80000000?bits^0x7fffffff:bits;}
static HRESULT CompareTile(Queue *q,const Command &cmd,HvxReply *reply,Tile &t,UINT nr,UINT nk,bool continuing){
    std::unique_ptr<ELISH_REDUCE_INPUT> tile(new(std::nothrow)ELISH_REDUCE_INPUT{});
    if(!tile)return E_OUTOFMEMORY;
    tile->fn=cmd.plan.reduce;
    Command work=cmd;work.packet.op=HvxReduce;
    for(UINT k=0;k<nk;){
        UINT start=continuing?1:0;
        tile->rows=min(128u,nk-k+start);
        for(UINT i=0;i<nr;i++)for(UINT j=0;j<tile->rows;j++){
            float v=j<start?(float)t.sum[i][0]:t.left[i][k+j-start];
            if(std::isnan(v))return DXGI_ERROR_UNSUPPORTED;
            UINT bits;memcpy(&bits,&v,4);tile->values[j][i]=tile->fn==9?bits:OrderKey(bits);
        }
        HRESULT hr=RunPacket(q,work,0,sizeof(ELISH_REDUCE_OUTPUT),reply,(const BYTE*)tile.get());
        if(FAILED(hr))return hr;
        for(UINT i=0;i<nr;i++){
            UINT bits;memcpy(&bits,reply->data+i*4,4);
            if(tile->fn!=9)bits=OrderKey(bits);
            float value;memcpy(&value,&bits,4);t.sum[i][0]=value;
        }
        k+=tile->rows-start;continuing=true;
    }
    return S_OK;
}
static HRESULT Contract(Queue *q,const Command &cmd,HvxReply *reply){
    const Plan &p=cmd.plan;const auto &a=p.a,&b=p.b,&c=p.c,&y=p.y;
    std::unique_ptr<Tile> tile(new(std::nothrow)Tile);
    if(!tile)return E_OUTOFMEMORY;
    std::unique_ptr<float[]> storage[4];
    const UINT sizes[]={a.extent,b.extent,y.extent,c.extent};
    for(UINT i=0;i<4;i++)if(sizes[i]){
        storage[i].reset(new(std::nothrow)float[sizes[i]]);
        if(!storage[i])return E_OUTOFMEMORY;
        if(i!=2){HRESULT hr=Access(q,cmd,i,0,sizes[i]*4,(BYTE*)storage[i].get(),false);if(FAILED(hr))return hr;}
    }
    auto x=storage[0].get(),w=storage[1].get(),out=storage[2].get(),bias=storage[3].get();
    auto &t=*tile;
    for(UINT n=0;n<p.batches;n++)for(UINT r=0;r<p.rows;r+=64)for(UINT col=0;col<p.cols;col+=128){
        const UINT nr=min(64u,p.rows-r),nc=min(128u,p.cols-col);
        const UINT batch=n/y.dim[1],channel=n%y.dim[1],group=n%p.groups;
        memset(t.sum,0,sizeof t.sum);memset(t.valid,0,sizeof t.valid);
        for(UINT base=0;base<p.depth;base+=256){
            const UINT nk=min(256u,p.depth-base);
            memset(t.left,0,sizeof t.left);memset(t.right,0,sizeof t.right);
            for(UINT k=0;k<nk;k++){
                UINT u=base+k;
                if(p.fn==Function::Gemm){
                    for(UINT i=0;i<nr;i++)t.left[i][k]=x[a.At(batch,channel,p.transA?u:r+i,p.transA?r+i:u)];
                    for(UINT j=0;j<nc;j++)t.right[k][j]=w[b.At(batch,channel,p.transB?col+j:u,p.transB?u:col+j)];
                }else if(p.fn==Function::Reduce){
                    t.right[k][0]=1;
                    for(UINT i=0;i<nr;i++){
                        UINT src=0,idx=r+i,red=u;
                        for(int d=3;d>=0;--d){
                            UINT &v=(p.axes&(1u<<d))?red:idx;
                            src+=v%a.dim[d]*a.stride[d];v/=a.dim[d];
                        }
                        float v=x[src];
                        if(p.reduce==3)v=std::fabs(v);
                        if(p.reduce==4 || p.reduce==11)v*=v;
                        if(p.reduce==6)v=std::exp(v);
                        t.left[i][k]=v;
                    }
                }else{
                    UINT kw=u%p.window[1],kh=(u/p.window[1])%p.window[0],ci=u/(p.window[0]*p.window[1]);
                    bool conv=p.fn==Function::Convolution;
                    for(UINT i=0;i<nr;i++){
                        UINT z=r+i,ow=z%y.dim[3],oh=z/y.dim[3]%y.dim[2],plane=z/(y.dim[2]*y.dim[3]);
                        UINT ih=oh*p.step[0]+kh*p.dilation[0]-p.pad[0],iw=ow*p.step[1]+kw*p.dilation[1]-p.pad[1];
                        if(ih>=a.dim[2] || iw>=a.dim[3]){
                            if(p.reduce==7)t.left[i][k]=-INFINITY;
                            continue;
                        }
                        t.left[i][k]=x[a.At(conv?n/p.groups:plane/a.dim[1],conv?group*b.dim[1]+ci:plane%a.dim[1],ih,iw)];
                        ++t.valid[i];
                    }
                    if(conv){
                        if(p.flip){kh=p.window[0]-1-kh;kw=p.window[1]-1-kw;}
                        for(UINT j=0;j<nc;j++)t.right[k][j]=w[b.At(group*p.cols+col+j,ci,kh,kw)];
                    }else t.right[k][0]=1;
                }
            }
            HRESULT hr=p.reduce>=7 && p.reduce<=9?CompareTile(q,cmd,reply,t,nr,nk,base!=0):
                MultiplyTile(q,cmd,reply,&t.left[0][0],&t.right[0][0],&t.sum[0][0]);
            if(FAILED(hr))return hr;
        }
        for(UINT i=0;i<nr;i++)for(UINT j=0;j<nc;j++){
            double value=t.sum[i][j]*p.alpha;UINT pos=r+i;
            if(p.fn==Function::Gemm){
                pos=y.At(batch,channel,r+i,col+j);
                if(bias)value+=(double)p.beta*bias[c.At(batch%c.dim[0],channel%c.dim[1],(r+i)%c.dim[2],(col+j)%c.dim[3])];
            }else if(p.fn==Function::Convolution){
                UINT co=group*p.cols+col+j;
                pos=y.At(n/p.groups,co,(r+i)/y.dim[3],(r+i)%y.dim[3]);
                if(bias)value+=bias[c.At(0,co,0,0)];
            }else if(p.fn==Function::Reduce){
                if(p.reduce==2)value/=p.depth;
                if(p.reduce==4)value=std::sqrt(value);
                if(p.reduce==5 || p.reduce==6)value=std::log(value);
            }else if(!p.reduce)value/=t.valid[i];
            out[pos]=p.relu && value<0?0.0f:(float)value;
        }
    }
    return Access(q,cmd,2,0,4*y.extent,(BYTE*)out,true);
}
