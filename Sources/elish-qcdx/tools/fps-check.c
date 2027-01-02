/* Counters measure display flips and reported VSync, not an application's render FPS. */
#include <windows.h>
#include <stdio.h>
typedef struct { DWORD Flips, Vsyncs; LARGE_INTEGER Qpc; } COUNTERS;
int main(void) {
    HANDLE h=CreateFileW(L"\\\\.\\ElishFps",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
    if(h==INVALID_HANDLE_VALUE) {printf("ElishFps open failed %lu\n",GetLastError());return 1;}
    COUNTERS a,b;DWORD n;LARGE_INTEGER f;QueryPerformanceFrequency(&f);
    if(!ReadFile(h,&a,sizeof a,&n,NULL)||n!=sizeof a) return 2;
    char shortBuffer[8];
    if(ReadFile(h,shortBuffer,sizeof shortBuffer,&n,NULL)||GetLastError()!=ERROR_INSUFFICIENT_BUFFER) return 3;
    Sleep(1200);
    if(!ReadFile(h,&b,sizeof b,&n,NULL)||n!=sizeof b||b.Qpc.QuadPart<=a.Qpc.QuadPart) return 4;
    double seconds=(double)(b.Qpc.QuadPart-a.Qpc.QuadPart)/f.QuadPart;
    printf("PASS ElishFps ABI16 short-read rejected; flips/s=%.2f vsyncs/s=%.2f\n",
        (DWORD)(b.Flips-a.Flips)/seconds,(DWORD)(b.Vsyncs-a.Vsyncs)/seconds);
    CloseHandle(h);return 0;
}
