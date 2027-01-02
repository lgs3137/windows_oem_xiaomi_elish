/* ARM64 Windows. Build with aarch64-w64-mingw32-clang -O2 readback.c -o readback.exe -ld3d11 -ldxgi -ldxguid */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#define CHECK(x) do { HRESULT hr=(x); if(FAILED(hr)){printf("FAIL %s %08lx\n",#x,(unsigned long)hr);return 2;} } while(0)
int main(void) {
    IDXGIFactory1 *factory=NULL;
    IDXGIAdapter1 *adapter=NULL;
    DXGI_ADAPTER_DESC1 desc={0};
    ID3D11Device *dev=NULL;
    ID3D11DeviceContext *ctx=NULL;
    ID3D11Texture2D *target=NULL,*readback=NULL;
    ID3D11RenderTargetView *view=NULL;
    D3D_FEATURE_LEVEL level;
    D3D11_TEXTURE2D_DESC td={257,129,1,1,DXGI_FORMAT_R8G8B8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET,0,0};
    CHECK(CreateDXGIFactory1(&IID_IDXGIFactory1,(void **)&factory));
    for(UINT i=0;;++i){
        HRESULT hr=IDXGIFactory1_EnumAdapters1(factory,i,&adapter);
        if(hr==DXGI_ERROR_NOT_FOUND){puts("No Qualcomm hardware adapter");return 3;}
        CHECK(hr); CHECK(IDXGIAdapter1_GetDesc1(adapter,&desc));
        printf("adapter %u vendor=%04x device=%04x flags=%x %ls\n",i,desc.VendorId,desc.DeviceId,desc.Flags,desc.Description);
        if(!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && (desc.VendorId==0x5143 || desc.VendorId==0x4d4f4351 || wcsstr(desc.Description,L"Adreno"))) break;
        IDXGIAdapter1_Release(adapter);
    }
    CHECK(D3D11CreateDevice((IDXGIAdapter*)adapter,D3D_DRIVER_TYPE_UNKNOWN,NULL,0,NULL,0,D3D11_SDK_VERSION,&dev,&level,&ctx));
    CHECK(ID3D11Device_CreateTexture2D(dev,&td,NULL,&target));
    CHECK(ID3D11Device_CreateRenderTargetView(dev,(ID3D11Resource*)target,NULL,&view));
    td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    CHECK(ID3D11Device_CreateTexture2D(dev,&td,NULL,&readback));
    for(UINT n=0;n<8;n++) {
        const FLOAT color[4]={!!(n&1),!!(n&2),!!(n&4),1};
        const UINT expected=0xff000000u|((n&1)?255:0)|((n&2)?0xff00:0)|((n&4)?0xff0000:0);
        D3D11_MAPPED_SUBRESOURCE map;
        ID3D11DeviceContext_ClearRenderTargetView(ctx,view,color);
        ID3D11DeviceContext_CopyResource(ctx,(ID3D11Resource*)readback,(ID3D11Resource*)target);
        CHECK(ID3D11DeviceContext_Map(ctx,(ID3D11Resource*)readback,0,D3D11_MAP_READ,0,&map));
        for(UINT y=0;y<td.Height;y++) for(UINT x=0;x<td.Width;x++) {
            UINT v=((UINT*)((BYTE*)map.pData+y*map.RowPitch))[x];
            if(v!=expected){printf("FAIL %u,%u got %08x expected %08x\n",x,y,v,expected);return 4;}
        }
        ID3D11DeviceContext_Unmap(ctx,(ID3D11Resource*)readback,0);
    }
    CHECK(ID3D11Device_GetDeviceRemovedReason(dev));
    printf("PASS D3D11 FL=%04x pixels=%u mismatches=0\n",level,td.Width*td.Height*8);
    ID3D11RenderTargetView_Release(view); ID3D11Texture2D_Release(readback); ID3D11Texture2D_Release(target);
    ID3D11DeviceContext_Release(ctx); ID3D11Device_Release(dev); IDXGIAdapter1_Release(adapter); IDXGIFactory1_Release(factory);
    return 0;
}