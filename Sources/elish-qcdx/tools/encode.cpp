// Native ARM64 Qualcomm encoder diagnostic. NV12 input, Annex B output.
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#define CHECK(x) do { HRESULT hr_=(x); if(FAILED(hr_)) {fprintf(stderr,"%s: %08lx (line %d)\n",#x,(unsigned long)hr_,__LINE__);return 1;} } while(0)
int wmain(int argc,wchar_t **argv){
    if(argc!=5 || (wcscmp(argv[1],L"hevc") && wcscmp(argv[1],L"h264")))return 2;
    const UINT frames=_wtoi(argv[4]);
    if(!frames || frames>600)return 2;
    setvbuf(stdout,NULL,_IONBF,0);
    bool hevc=!wcscmp(argv[1],L"hevc");
    CHECK(CoInitializeEx(nullptr,COINIT_MULTITHREADED));CHECK(MFStartup(MF_VERSION));
    CLSID id;
    CHECK(CLSIDFromString(hevc?L"{5AAFFE75-4EA4-424C-89E3-4A1E3F9A570D}":L"{7790EE16-08E3-426D-AADA-F96774308EA1}",&id));
    // Keep the CLSID fallback for diagnostics only. Never mask an activation failure.
    IMFActivate **list=nullptr; UINT count=0; ComPtr<IMFActivate> selected;
    MFT_REGISTER_TYPE_INFO outType={MFMediaType_Video,hevc?MFVideoFormat_HEVC:MFVideoFormat_H264};
    CHECK(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,MFT_ENUM_FLAG_HARDWARE,nullptr,&outType,&list,&count));
    for(UINT i=0;i<count;i++){
        GUID clsid={};
        if(SUCCEEDED(list[i]->GetGUID(MFT_TRANSFORM_CLSID_Attribute,&clsid)) && clsid==id)selected=list[i];
        list[i]->Release();
    }
    CoTaskMemFree(list);
    printf("MFTEnumEx Qualcomm=%u\n",selected?1:0);
    ComPtr<IMFTransform> tr;
    if(selected){
        CHECK(selected->ActivateObject(IID_PPV_ARGS(&tr)));
        printf("IMFActivate::ActivateObject S_OK\n");
    }else{
        CHECK(CoCreateInstance(id,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&tr)));
        printf("CoCreateInstance fallback\n");
    }
    ComPtr<IMFAttributes> a;
    CHECK(tr->GetAttributes(&a)); CHECK(a->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK,TRUE));
    ComPtr<IMFMediaEventGenerator> events;CHECK(tr.As(&events));
    const UINT w=640,h=360,rate=24,bytes=w*h*3/2;
    for(int j=0;j<2;++j){
        ComPtr<IMFMediaType> mt;CHECK(MFCreateMediaType(&mt));
        CHECK(mt->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video));
        CHECK(mt->SetGUID(MF_MT_SUBTYPE,j?MFVideoFormat_NV12:(hevc?MFVideoFormat_HEVC:MFVideoFormat_H264)));
        CHECK(MFSetAttributeSize(mt.Get(),MF_MT_FRAME_SIZE,w,h));
        CHECK(MFSetAttributeRatio(mt.Get(),MF_MT_FRAME_RATE,rate,1));
        CHECK(MFSetAttributeRatio(mt.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1));
        CHECK(mt->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive));
        if(j){CHECK(mt->SetUINT32(MF_MT_DEFAULT_STRIDE,w));CHECK(tr->SetInputType(0,mt.Get(),0));}
        else {CHECK(mt->SetUINT32(MF_MT_AVG_BITRATE,4000000));CHECK(mt->SetUINT32(MF_MT_MPEG2_PROFILE,hevc?1:77));CHECK(tr->SetOutputType(0,mt.Get(),0));}
    }
    MFT_OUTPUT_STREAM_INFO info={}; CHECK(tr->GetOutputStreamInfo(0,&info));
    printf("%ls flags %lx size %lu\n",argv[1],info.dwFlags,info.cbSize);
    FILE *input=_wfopen(argv[2],L"rb"),*output=_wfopen(argv[3],L"wb");if(!input||!output)return 3;
    CHECK(tr->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING,0));
    CHECK(tr->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM,0));
    UINT sent=0,received=0;
    ULONGLONG start=GetTickCount64();
    for(;;){
        if(GetTickCount64()-start>30000){fprintf(stderr,"Timed out %u/%u\n",sent,received);return 4;}
        ComPtr<IMFMediaEvent> event;HRESULT status=events->GetEvent(MF_EVENT_FLAG_NO_WAIT,&event);
        if(status==MF_E_NO_EVENTS_AVAILABLE){Sleep(1);continue;}
        CHECK(status);MediaEventType type; CHECK(event->GetType(&type));CHECK(event->GetStatus(&status));CHECK(status);
        if(type==METransformNeedInput && sent<frames){
            ComPtr<IMFSample> s;ComPtr<IMFMediaBuffer> buf;CHECK(MFCreateSample(&s));CHECK(MFCreateMemoryBuffer(bytes,&buf));
            BYTE *p;CHECK(buf->Lock(&p,nullptr,nullptr));if(fread(p,1,bytes,input)!=bytes)return 5;
            CHECK(buf->Unlock());CHECK(buf->SetCurrentLength(bytes));CHECK(s->AddBuffer(buf.Get()));
            CHECK(s->SetSampleTime(10000000LL*sent/rate));CHECK(s->SetSampleDuration(10000000LL*(sent+1)/rate-10000000LL*sent/rate));
            CHECK(tr->ProcessInput(0,s.Get(),0));
            if(++sent==frames){CHECK(tr->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM,0));CHECK(tr->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN,0));}
        }else if(type==METransformHaveOutput){
            MFT_OUTPUT_DATA_BUFFER data={};DWORD flags=0;
            ComPtr<IMFSample> sample;
            if(!(info.dwFlags&MFT_OUTPUT_STREAM_PROVIDES_SAMPLES)){
                ComPtr<IMFMediaBuffer> b; CHECK(MFCreateMemoryBuffer(info.cbSize,&b));CHECK(MFCreateSample(&sample));CHECK(sample->AddBuffer(b.Get()));data.pSample=sample.Get();
            }
            HRESULT r=tr->ProcessOutput(0,1,&data,&flags);
            if(data.pEvents)data.pEvents->Release();
            if(!sample)sample.Attach(data.pSample);
            CHECK(r);if(!sample)return 6;
            ComPtr<IMFMediaBuffer> b;CHECK(sample->ConvertToContiguousBuffer(&b));BYTE *p;DWORD n;
            CHECK(b->Lock(&p,nullptr,&n)); if(!n||fwrite(p,1,n,output)!=n)return 7;CHECK(b->Unlock());++received;
        }else if(type==METransformDrainComplete)break;
    }
    CHECK(tr->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING,0));
    printf("sent=%u received=%u bytes=%ld\n",sent,received,ftell(output));fclose(input);if(fclose(output))return 9;
    a.Reset();events.Reset();tr.Reset();
    if(selected){CHECK(selected->ShutdownObject());selected.Reset();}
    MFShutdown();CoUninitialize();return received==frames?0:8;
}
