#include <windows.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <cstring>
int main(int argc,char **argv) {
    UINT32 np=0,nm=0; LONG e=GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&np,&nm);
    if(e) return printf("DisplayConfig sizes=%ld\n",e),1;
    auto p=new DISPLAYCONFIG_PATH_INFO[np]; auto m=new DISPLAYCONFIG_MODE_INFO[nm];
    e=QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&np,p,&nm,m,nullptr);
    if(e) return printf("DisplayConfig query=%ld\n",e),1;
    for(UINT32 i=0;i<np;++i) {
        auto t=p[i].targetInfo;
        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO c={}; c.header.type=DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
        c.header.size=sizeof(c); c.header.adapterId=t.adapterId; c.header.id=t.id;
        e=DisplayConfigGetDeviceInfo(&c.header);
        printf("target=%u query=%ld supported=%u enabled=%u forceDisabled=%u bpc=%u colorEncoding=%u\n",t.id,e,c.advancedColorSupported,c.advancedColorEnabled,c.advancedColorForceDisabled,c.bitsPerColorChannel,c.colorEncoding);
        if(argc==2 && (!strcmp(argv[1],"--hdr-on") || !strcmp(argv[1],"--hdr-off"))) {
            DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE s={}; s.header=c.header;
            s.header.type=DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE; s.header.size=sizeof(s);
            s.enableAdvancedColor=!strcmp(argv[1],"--hdr-on"); e=DisplayConfigSetDeviceInfo(&s.header);
            printf("set HDR=%u result=%ld\n",s.enableAdvancedColor,e); if(e) return 2;
        }
    }
    IDXGIFactory1 *f=nullptr; if(FAILED(CreateDXGIFactory1(IID_IDXGIFactory1,(void **)&f))) return 3;
    for(UINT a=0;;++a) {
        IDXGIAdapter1 *ad=nullptr; if(f->EnumAdapters1(a,&ad)==DXGI_ERROR_NOT_FOUND) break;
        for(UINT o=0;;++o) {
            IDXGIOutput *out=nullptr; if(ad->EnumOutputs(o,&out)==DXGI_ERROR_NOT_FOUND) break;
            IDXGIOutput6 *six=nullptr; if(SUCCEEDED(out->QueryInterface(IID_IDXGIOutput6,(void **)&six))) {
                DXGI_OUTPUT_DESC1 d={}; if(SUCCEEDED(six->GetDesc1(&d)))
                    printf("DXGI %ls bpc=%u colorSpace=%u luminance=%.4f..%.2f fullFrame=%.2f primaries=%.4f,%.4f %.4f,%.4f %.4f,%.4f white=%.4f,%.4f\n",d.DeviceName,d.BitsPerColor,d.ColorSpace,d.MinLuminance,d.MaxLuminance,d.MaxFullFrameLuminance,d.RedPrimary[0],d.RedPrimary[1],d.GreenPrimary[0],d.GreenPrimary[1],d.BluePrimary[0],d.BluePrimary[1],d.WhitePoint[0],d.WhitePoint[1]);
                six->Release();
            } out->Release();
        } ad->Release();
    } f->Release(); delete[] p; delete[] m; return 0;
}
