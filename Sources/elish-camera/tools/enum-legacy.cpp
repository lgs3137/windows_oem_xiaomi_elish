// Enumerate the exact DirectShow category used by many desktop calling applications.
#include <windows.h>
#include <dshow.h>
#include <cstdio>
int main() {
    HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED); if(FAILED(hr)) return 1;
    ICreateDevEnum *dev=nullptr;
    hr=CoCreateInstance(CLSID_SystemDeviceEnum,nullptr,CLSCTX_INPROC_SERVER,IID_ICreateDevEnum,(void **)&dev);
    if(FAILED(hr)) return printf("SystemDeviceEnum=%08lx\n",hr),2;
    IEnumMoniker *e=nullptr; hr=dev->CreateClassEnumerator(CLSID_VideoInputDeviceCategory,&e,0);
    unsigned count=0;
    if(hr==S_OK) {
        IMoniker *m=nullptr;
        while(e->Next(1,&m,nullptr)==S_OK) {
            IPropertyBag *b=nullptr;
            if(SUCCEEDED(m->BindToStorage(nullptr,nullptr,IID_IPropertyBag,(void **)&b))) {
                VARIANT n,id; VariantInit(&n); VariantInit(&id);
                b->Read(L"FriendlyName",&n,nullptr); b->Read(L"DevicePath",&id,nullptr);
                printf("%u %ls %ls\n",count++,n.vt==VT_BSTR?n.bstrVal:L"?",id.vt==VT_BSTR?id.bstrVal:L"?");
                VariantClear(&n); VariantClear(&id); b->Release();
            } m->Release();
        } e->Release();
    } dev->Release(); CoUninitialize(); printf("DirectShow sources=%u\n",count); return count?0:3;
}
