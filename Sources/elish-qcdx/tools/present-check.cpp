// Bounded, composed-window presentation measurement. Run in the console session.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <dwmapi.h>
#include <cstdio>
#include <vector>
#include <algorithm>
#define HR(x) do { HRESULT e=(x); if(FAILED(e)){printf("%s failed %08lx\n",#x,e);return 2;} } while(0)
int main() {
    SetProcessDPIAware();
    WNDCLASSW wc={}; wc.lpfnWndProc=DefWindowProcW;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"ElishPresentCheck";
    RegisterClassW(&wc);
    HWND w=CreateWindowW(wc.lpszClassName,L"Elish display measurement (12 seconds)",WS_OVERLAPPED|WS_CAPTION|WS_VISIBLE,80,80,1000,1400,nullptr,nullptr,wc.hInstance,nullptr);
    if(!w)return 1;
    ID3D11Device *d=nullptr;ID3D11DeviceContext *c=nullptr;IDXGISwapChain *s=nullptr;
    DXGI_SWAP_CHAIN_DESC sd={};sd.BufferDesc.Width=960;sd.BufferDesc.Height=1280;sd.BufferDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count=1;sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;sd.BufferCount=2;sd.OutputWindow=w;sd.Windowed=TRUE;sd.SwapEffect=DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    HR(D3D11CreateDeviceAndSwapChain(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&sd,&s,&d,nullptr,&c));
    IDXGIDevice1 *gd=nullptr;HR(d->QueryInterface(IID_IDXGIDevice1,(void**)&gd));gd->SetMaximumFrameLatency(1);gd->Release();
    ID3D11Texture2D *b=nullptr;ID3D11RenderTargetView *v=nullptr;HR(s->GetBuffer(0,IID_ID3D11Texture2D,(void**)&b));HR(d->CreateRenderTargetView(b,nullptr,&v));b->Release();
    LARGE_INTEGER f,t,start,prev;QueryPerformanceFrequency(&f);QueryPerformanceCounter(&start);prev=start;
    DWM_TIMING_INFO before={};before.cbSize=sizeof(before);DwmGetCompositionTimingInfo(nullptr,&before);
    std::vector<double> dt;MSG msg;unsigned n=0;
    for(;;){
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);}
        QueryPerformanceCounter(&t);double elapsed=double(t.QuadPart-start.QuadPart)/f.QuadPart;if(elapsed>=12)break;
        float color[4]={.08f+float(n%120)*.001f,.12f,.16f,1};c->ClearRenderTargetView(v,color);HR(s->Present(1,0));
        QueryPerformanceCounter(&t);if(elapsed>2)dt.push_back(double(t.QuadPart-prev.QuadPart)*1000/f.QuadPart);prev=t;++n;
    }
    DWM_TIMING_INFO after={};after.cbSize=sizeof(after);DwmGetCompositionTimingInfo(nullptr,&after);
    double sum=0;unsigned over=0;for(auto x:dt){sum+=x;if(x>12.5)++over;}std::sort(dt.begin(),dt.end());
    if(dt.empty())return 3;
    printf("samples=%zu fps=%.2f meanMs=%.3f p50=%.3f p95=%.3f p99=%.3f max=%.3f over12.5ms=%u\n",dt.size(),dt.size()*1000/sum,sum/dt.size(),dt[dt.size()/2],dt[dt.size()*95/100],dt[dt.size()*99/100],dt.back(),over);
    printf("DWM refresh=%u/%u composed=%llu displayed=%llu late=%llu missed=%llu outstanding=%u\n",after.rateRefresh.uiNumerator,after.rateRefresh.uiDenominator,after.cFrame-before.cFrame,after.cFramesDisplayed-before.cFramesDisplayed,after.cFramesLate-before.cFramesLate,after.cFramesMissed-before.cFramesMissed,after.cFramesOutstanding);
    HR(d->GetDeviceRemovedReason());v->Release();s->Release();c->Release();d->Release();DestroyWindow(w);return 0;
}
