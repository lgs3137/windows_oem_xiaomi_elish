// ARM64 Media Foundation end-to-end test. Saves only the last native sample if requested.
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
using Microsoft::WRL::ComPtr;
#define CHECK(x) do { HRESULT hr_=(x); if (FAILED(hr_)) {printf("%s: 0x%08lX\n",#x,hr_);return 1;} } while (0)
static int test(unsigned frames, const wchar_t *path, const GUID &requested, bool rear, bool depth) {
    ComPtr<IMFAttributes> a;
    CHECK(MFCreateAttributes(&a,1));
    CHECK(a->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID));
    IMFActivate **list=nullptr; UINT32 n=0;
    CHECK(MFEnumDeviceSources(a.Get(),&list,&n));
    ComPtr<IMFActivate> cam;
    for (unsigned i=0;i<n;i++) {
        WCHAR name[256]={}, id[1024]={};
        list[i]->GetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME,name,256,nullptr);
        list[i]->GetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,id,1024,nullptr);
        printf("device %ls %ls\n",name,id);
        if (wcsstr(_wcslwr(id),depth?L"elish_camera_depth":rear?L"elish_camera_rear":L"elish_camera_avstream")) cam=list[i];
        list[i]->Release();
    }
    CoTaskMemFree(list); if(!cam){puts("No elish AVStream source");return 2;}
    ComPtr<IMFMediaSource> src;
    CHECK(cam->ActivateObject(IID_PPV_ARGS(&src)));
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFAttributes> opts;
    CHECK(MFCreateAttributes(&opts,1));
    CHECK(opts->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS,TRUE));
    CHECK(MFCreateSourceReaderFromMediaSource(src.Get(),opts.Get(),&reader));
    constexpr DWORD stream=MF_SOURCE_READER_FIRST_VIDEO_STREAM;
    ComPtr<IMFMediaType> type;
    bool selected=false;
    for(DWORD idx=0;idx<32;++idx) {
        ComPtr<IMFMediaType> candidate;
        HRESULT hr=reader->GetNativeMediaType(stream,idx,&candidate);
        if(hr==MF_E_NO_MORE_TYPES) break;
        CHECK(hr);
        GUID subtype;
        CHECK(candidate->GetGUID(MF_MT_SUBTYPE,&subtype));
        printf("offered subtype=%08lX\n",subtype.Data1);
        if(subtype==requested){
            CHECK(reader->SetCurrentMediaType(stream,nullptr,candidate.Get()));
            selected=true;
            break;
        }
    }
    if(!selected) return 3;
    CHECK(reader->GetCurrentMediaType(stream,&type));
    GUID fmt; UINT32 w,h;
    CHECK(type->GetGUID(MF_MT_SUBTYPE,&fmt)); CHECK(MFGetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,&w,&h));
    bool nv12=fmt==MFVideoFormat_NV12;
    unsigned step=nv12?1:(fmt==MFVideoFormat_RGB32?4:3);
    printf("native %u x %u subtype=%08lX\n",w,h,fmt.Data1);
    if(fmt!=requested || w!=1280 || h!=960) return 3;
    unsigned expected=nv12?w*h*3/2:w*h*step;
    unsigned yMin=255,yMax=0,uvMin=255,uvMax=0;
    ULONGLONG t0=GetTickCount64(),first=0; LONGLONG last=-1; unsigned changed=0,prev=0;
    unsigned got=0;
    for(unsigned attempt=0; got<frames && attempt<frames+32; attempt++) {
        DWORD flags=0;LONGLONG ts;ComPtr<IMFSample> s;
        CHECK(reader->ReadSample(stream,0,nullptr,&flags,&ts,&s));
        if(flags&(MF_SOURCE_READERF_ERROR|MF_SOURCE_READERF_ENDOFSTREAM|MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) return 4;
        if(!s)continue;
        ComPtr<IMFMediaBuffer> buf; CHECK(s->ConvertToContiguousBuffer(&buf));
        BYTE *p;DWORD len; CHECK(buf->Lock(&p,nullptr,&len));
        if(len!=expected){buf->Unlock();printf("bad size %lu\n",len);return 5;}
        unsigned hash=2166136261u; unsigned long long sum=0;
        for(unsigned j=nv12?0:1;j<w*h*step;j+=step){
            hash=(hash^p[j])*16777619u;sum+=p[j];
            if(nv12){if(p[j]<yMin)yMin=p[j];if(p[j]>yMax)yMax=p[j];}
        }
        if(nv12) for(unsigned j=w*h;j<len;++j){
            if(p[j]<uvMin)uvMin=p[j];if(p[j]>uvMax)uvMax=p[j];
        }
        if(!got)first=GetTickCount64();else if(prev!=hash && ts>last)changed++;
        printf("frame=%u time=%llu ms pts=%lld bytes=%lu hash=%08X mean=%.2f\n",++got,GetTickCount64()-t0,ts,len,hash,double(sum)/(w*h));
        prev=hash;last=ts;
        if(got==frames && path){FILE *f=_wfopen(path,L"wbx");if(!f){buf->Unlock();return 6;}bool ok=fwrite(p,1,len,f)==len;fclose(f);if(!ok){buf->Unlock();return 7;}}
        CHECK(buf->Unlock());
    }
    double seconds=double(GetTickCount64()-first)/1000;
    printf("got=%u changed=%u fps=%.2f\n",got,changed,seconds>0?(got-1)/seconds:0);
    reader.Reset();src->Shutdown();cam->ShutdownObject();
    if(nv12){
        printf("Y=%u..%u UV=%u..%u\n",yMin,yMax,uvMin,uvMax);
        if(yMin<16 || yMax>235 || yMin==yMax || uvMin<16 || uvMax>240) return 10;
    }
    return got==frames && changed==frames-1 ? 0 : 8;
}
int wmain(int argc,wchar_t **argv){
    setvbuf(stdout,nullptr,_IONBF,0); unsigned frames=argc>1?_wtoi(argv[1]):10;
    if(frames<2||frames>10000)return 9;
    CHECK(CoInitializeEx(nullptr,COINIT_MULTITHREADED));CHECK(MFStartup(MF_VERSION));
    const wchar_t *format=argc>3?argv[3]:L"rgb32";
    if(wcscmp(format,L"rgb32") && wcscmp(format,L"rgb24") && wcscmp(format,L"nv12"))return 9;
    GUID requested=!wcscmp(format,L"nv12")?MFVideoFormat_NV12:
                   !wcscmp(format,L"rgb24")?MFVideoFormat_RGB24:MFVideoFormat_RGB32;
    int rc=test(frames,argc>2 && wcscmp(argv[2],L"-")?argv[2]:nullptr,requested,argc>4 && !wcscmp(argv[4],L"rear"),argc>4 && !wcscmp(argv[4],L"depth"));MFShutdown();CoUninitialize();return rc;
}
