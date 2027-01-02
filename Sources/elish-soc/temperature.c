/* Read-only TSENS and WDDM telemetry probe. Same API queried by desktop GPU tools. */
#define COBJMACROS
#include <windows.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
typedef struct { LUID luid; UINT adapter; } OPEN;
typedef struct { UINT adapter,type; void *data; UINT size; } QUERY;
typedef struct { UINT physical; UINT64 mem,maxmem,oc,bandwidth,pcie; ULONG fan,power,temp; UCHAR override; } PERF;
typedef struct { UINT physical; UINT64 bandwidth,pcie; ULONG fan,max,warning; } CAPS;
_Static_assert(sizeof(PERF)==64 && offsetof(PERF,temp)==56,"KMT PERF ABI");
_Static_assert(sizeof(CAPS)==40 && sizeof(QUERY)==24,"KMT CAPS ABI");
int main(void) {
    HANDLE h=CreateFileW(L"\\\\.\\QCOM_PEPDriver",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
    LONG cpu=-9999; unsigned valid=0;int result=0;
    if(h==INVALID_HANDLE_VALUE){printf("PEP open error %lu\n",GetLastError());result=1;}
    else {
        for(SHORT i=0;i<16;i++) {
            USHORT k=0;DWORD n=0;
            if(DeviceIoControl(h,0x002a4008,&i,2,&k,2,&n,NULL) && n==2 && k) {
                LONG c=(LONG)k-2730;
                printf("TSENS0[%02d]=%ld.%ld C%s\n",i,c/10,labs(c%10),i==15?" GPU top":i?" CPU/core or cluster":" AOSS");
                if(i>=1 && i<=14 && c>cpu) cpu=c;
                valid++;
            } else {printf("TSENS0[%02d] unavailable error=%lu\n",i,GetLastError());result=1;}
        }
        if(cpu!=-9999)printf("CPU aggregate=%ld.%ld C valid=%u/16\n",cpu/10,labs(cpu%10),valid);
        CloseHandle(h);
    }
    HMODULE g=LoadLibraryW(L"gdi32.dll");
    LONG (WINAPI *open)(OPEN*)=(void*)GetProcAddress(g,"D3DKMTOpenAdapterFromLuid");
    LONG (WINAPI *query)(QUERY*)=(void*)GetProcAddress(g,"D3DKMTQueryAdapterInfo");
    LONG (WINAPI *close)(UINT*)=(void*)GetProcAddress(g,"D3DKMTCloseAdapter");
    IDXGIFactory1 *factory=NULL;IDXGIAdapter1 *a=NULL;
    if(!open||!query||!close||FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1,(void**)&factory)))return 2;
    for(UINT i=0;IDXGIFactory1_EnumAdapters1(factory,i,&a)==S_OK;i++) {
        DXGI_ADAPTER_DESC1 d;IDXGIAdapter1_GetDesc1(a,&d);
        if(!(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)) {
            OPEN o={d.AdapterLuid,0};LONG st=open(&o);
            if(st>=0) {
                PERF p={0};CAPS c={0};QUERY q={o.adapter,62,&p,sizeof p};
                st=query(&q);printf("GPU PERF status=%08lx temperature=%lu.%lu C\n",st,p.temp/10,p.temp%10);
                if(st<0 || !p.temp)result=1;
                q.type=63;q.data=&c;q.size=sizeof c;st=query(&q);
                printf("GPU CAPS status=%08lx max=%lu warning=%lu (deci-C)\n",st,c.max,c.warning);
                close(&o.adapter);
            }else result=1;
        }
        IDXGIAdapter1_Release(a);
    }
    IDXGIFactory1_Release(factory);return result;
}
