/* Sample the WDDM node clock before, during and after a bounded 3D workload. */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdint.h>
/* llvm-mingw does not include d3dkmthk.h. ARM64 layout, WDDM 2.5+. */
typedef struct { LUID luid; UINT adapter; } OPEN;
typedef struct { UINT adapter,type; void *data; UINT size; } QUERY;
typedef struct { UINT node,physical; UINT64 hz,max,oc; UINT mv,maxmv,ocmv; UINT64 latency; } PERF;
_Static_assert(sizeof(PERF)==56 && sizeof(QUERY)==24,"KMT ABI");
#define CHECK(x) do { HRESULT hr=(x); if(FAILED(hr)){printf("%s failed %08lx\n",#x,hr);return 2;} } while(0)
int main(void) {
    HMODULE g=LoadLibraryW(L"gdi32.dll");
    LONG (WINAPI *openAdapter)(OPEN*)=(void*)GetProcAddress(g,"D3DKMTOpenAdapterFromLuid");
    LONG (WINAPI *query)(QUERY*)=(void*)GetProcAddress(g,"D3DKMTQueryAdapterInfo");
    LONG (WINAPI *closeAdapter)(UINT*)=(void*)GetProcAddress(g,"D3DKMTCloseAdapter");
    if(!openAdapter || !query || !closeAdapter)return 1;
    ID3D11Device *d; ID3D11DeviceContext *c; IDXGIDevice *gd; IDXGIAdapter *a; DXGI_ADAPTER_DESC ad;
    CHECK(D3D11CreateDevice(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,0,NULL,0,D3D11_SDK_VERSION,&d,NULL,&c));
    CHECK(ID3D11Device_QueryInterface(d,&IID_IDXGIDevice,(void**)&gd));CHECK(IDXGIDevice_GetAdapter(gd,&a));
    CHECK(IDXGIAdapter_GetDesc(a,&ad)); if(!wcsstr(ad.Description,L"Adreno"))return 3;
    OPEN o={ad.AdapterLuid}; CHECK(openAdapter(&o));
    const char src[]="RWStructuredBuffer<uint> y:register(u0); [numthreads(128,1,1)] void main(uint3 id:SV_DispatchThreadID){uint a=id.x; [loop]for(uint i=0;i<256;i++)a=(a^(a>>5))*1664525u+i; y[id.x]=a;}";
    ID3DBlob *blob;ID3D11ComputeShader *cs; ID3D11Buffer *b,*stage;ID3D11UnorderedAccessView *u;
    CHECK(D3DCompile(src,sizeof(src)-1,NULL,NULL,NULL,"main","cs_5_0",0,0,&blob,NULL));
    CHECK(ID3D11Device_CreateComputeShader(d,ID3D10Blob_GetBufferPointer(blob),ID3D10Blob_GetBufferSize(blob),NULL,&cs));
    D3D11_BUFFER_DESC bd={1024*1024,D3D11_USAGE_DEFAULT,D3D11_BIND_UNORDERED_ACCESS,0,D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,4};
    CHECK(ID3D11Device_CreateBuffer(d,&bd,NULL,&b));CHECK(ID3D11Device_CreateUnorderedAccessView(d,(ID3D11Resource*)b,NULL,&u));
    bd.Usage=D3D11_USAGE_STAGING;bd.BindFlags=bd.MiscFlags=bd.StructureByteStride=0;bd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    CHECK(ID3D11Device_CreateBuffer(d,&bd,NULL,&stage));
    ID3D11DeviceContext_CSSetShader(c,cs,NULL,0);ID3D11DeviceContext_CSSetUnorderedAccessViews(c,0,1,&u,NULL);
    UINT frames=0,prev=0,lo=UINT_MAX,hi=0,idle=UINT_MAX;
    ULONGLONG start=GetTickCount64(),next=0;
    for(;;){
        ULONGLONG ms=GetTickCount64()-start; if(ms>=10500)break;
        BOOL load=ms>=2000 && ms<8000;
        if(ms>=next){
            PERF p={0};QUERY q={o.adapter,61,&p,sizeof p}; LONG st=query(&q);
            printf("%5llu ms %s status=%08lx kHz=%llu max=%llu mV=%u batches=%u\n",ms,load?"busy":"idle",st,p.hz/1000,p.max/1000,p.mv,frames-prev);
            if(!st && p.hz){UINT k=p.hz/1000; if(load){lo=min(lo,k);hi=max(hi,k);}else idle=min(idle,k);}
            prev=frames;next=ms+200;
        }
        if(!load){Sleep(30);continue;}
        for(int j=0;j<4;j++) ID3D11DeviceContext_Dispatch(c,2048,1,1);
        ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)stage,(ID3D11Resource*)b);
        D3D11_MAPPED_SUBRESOURCE m;CHECK(ID3D11DeviceContext_Map(c,(ID3D11Resource*)stage,0,D3D11_MAP_READ,0,&m));
        UINT v=frames%262144,ref=v; for(UINT i=0;i<256;i++)ref=(ref^(ref>>5))*1664525u+i;
        if(((UINT*)m.pData)[v]!=ref)return 4;
        ID3D11DeviceContext_Unmap(c,(ID3D11Resource*)stage,0);frames++;
    }
    closeAdapter(&o.adapter);CHECK(ID3D11Device_GetDeviceRemovedReason(d));
    printf("GPU kHz idleMin=%u busyMin=%u busyMax=%u checked=%u\n",idle,lo,hi,frames);
    return frames && hi>idle?0:5;
}
