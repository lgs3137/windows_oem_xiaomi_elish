/* npu.exe: speed and correctness test for the compute DSP. Multiplies random matrices on the DSP and checks every result on the processor. */
#include <windows.h>
#include <stdio.h>
#include "npu.h"

static BYTE A[64 * 256], B[256 * 128], In[sizeof(NPU_CALL) + 16 + sizeof A + sizeof B], Out[8 + 16 + 64 * 512];
static DWORD Ref[64 * 128];

int main(int argc,char **argv)
{
    WCHAR target[512];
    if (!QueryDosDeviceW(L"cdsprpc", target, ARRAYSIZE(target)) || _wcsicmp(target,L"\\Device\\cdsprpc") ||
        QueryDosDeviceW(L"ElishNpu", target, ARRAYSIZE(target)) || GetLastError() != ERROR_FILE_NOT_FOUND) {
        puts("Unexpected CDSP device links");
        return 2;
    }
    puts("CDSP link OK (cdsprpc)");
    HANDLE h = CreateFileW(ELISH_CDSP_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    NPU_INFO info = {0};
    NPU_CALL *c = (NPU_CALL *)In;
    DWORD n, id = 0, *w, seed = GetTickCount(), lv, total = 0;
    static const DWORD level[3] = {1, 4, 6};
    if (h == INVALID_HANDLE_VALUE) {
        printf("no NPU driver (error %lu)\n", GetLastError());
        return 1;
    }
    if (argc==2 && !strcmp(argv[1],"--stats")) {
        NPU_STATS a={0},b={0};
        if (!DeviceIoControl(h,NPU_IOCTL_STATS,NULL,0,&a,sizeof a,&n,NULL) || n!=sizeof a || a.Version!=1) return 4;
        Sleep(1000);
        if (!DeviceIoControl(h,NPU_IOCTL_STATS,NULL,0,&b,sizeof b,&n,NULL) || n!=sizeof b || b.Version!=1 || b.TimestampUs<=a.TimestampUs) return 4;
        CloseHandle(h);
        double busy=100.0*(b.BusyUs-a.BusyUs)/(b.TimestampUs-a.TimestampUs);
        printf("HVX state=%u jobs=%llu busy_us=%llu cycles=%llu completed_window=%.3f%%\n",
               b.State,b.Completed,b.BusyUs,b.Cycles,busy>100.0?100.0:busy);
        if (b.LastBusyUs && b.LastCycles) printf("last_job_MHz=%.3f age_ms=%llu\n",(double)b.LastCycles/b.LastBusyUs,(b.TimestampUs-b.LastEndUs)/1000);
        else puts("last_job_MHz=n/a");
        printf("CDSP bytes reserved=%llu mapped=%llu resident=%llu active_pool=%llu peak_pool=%llu\n",
               b.ReservedBytes,b.MappedBytes,b.ReservedBytes+b.MappedBytes,b.ActiveBytes,b.PeakActiveBytes);
        return 0;
    }
    if (argc>1) {
        if (argc!=2 || strcmp(argv[1],"--enumerate-hvx")) return 2;
        BOOL ok=DeviceIoControl(h,NPU_IOCTL_ENUMERATE_HVX,NULL,0,NULL,0,&n,NULL);
        if (!ok) printf("HVX enumeration failed %lu\n",GetLastError());
        CloseHandle(h);
        return ok?0:3;
    }
    if (!DeviceIoControl(h, NPU_IOCTL_OPEN, "elish_npu", sizeof "elish_npu", &id, 4, &n, NULL)) {
        printf("program not loaded (error %lu), see C:\\Windows\\Temp\\elish-cdsp.log\n", GetLastError());
        return 1;
    }
    DeviceIoControl(h, NPU_IOCTL_INFO, NULL, 0, &info, sizeof info, &n, NULL);
    printf("DSP running, started in %u ms\n", info.StartMs);
    for (n = 0; n < sizeof A; n++)
        A[n] = (BYTE)((seed = seed * 1664525u + 1013904223u) >> 24);
    for (n = 0; n < sizeof B; n++)
        B[n] = (BYTE)((seed = seed * 1664525u + 1013904223u) >> 24);
    for (DWORD i = 0; i < 64; i++)
        for (DWORD j = 0; j < 128; j++)
            for (DWORD k = 0; k < 256; k++)
                Ref[i * 128 + j] += (DWORD)A[i * 256 + k] * B[(k / 4) * 512 + j * 4 + (k & 3)];
    for (lv = 0; lv < 3; lv++) {
        DWORD bad = 0, t;
        ZeroMemory(In, sizeof In); /* clock level */
        c->Handle = id, c->Method = 0, c->Inputs = 1, c->Outputs = 1, c->Length[0] = 4, c->Length[1] = 8;
        w = (DWORD *)(c + 1);
        w[0] = level[lv];
        if (!DeviceIoControl(h, NPU_IOCTL_CALL, In, sizeof *c + 8, Out, 16, &n, NULL) || n != 16 || *(DWORD *)Out || *(DWORD *)(Out + 8)) {
            printf("clock level %lu failed (error %lu, result %lx)\n", level[lv], GetLastError(), *(DWORD *)Out);
            return 1;
        }
        ZeroMemory(In, sizeof In); /* 500 x (64x256 * 256x128) */
        c->Handle = id, c->Method = 1, c->Inputs = 3, c->Outputs = 2;
        c->Length[0] = 12, c->Length[1] = sizeof A, c->Length[2] = sizeof B, c->Length[3] = 16, c->Length[4] = 64 * 512;
        w = (DWORD *)(c + 1);
        w[0] = 64, w[1] = 256, w[2] = 500;
        CopyMemory((BYTE *)(c + 1) + 16, A, sizeof A);
        CopyMemory((BYTE *)(c + 1) + 16 + sizeof A, B, sizeof B);
        t = GetTickCount();
        if (!DeviceIoControl(h, NPU_IOCTL_CALL, In, sizeof In, Out, sizeof Out, &n, NULL) || n != sizeof Out || *(DWORD *)Out || !*(DWORD *)(Out + 12) || *(DWORD *)(Out + 20)) {
            printf("matrix job failed (error %lu, result %lx)\n", GetLastError(), *(DWORD *)Out);
            return 1;
        }
        t = GetTickCount() - t;
        for (DWORD i = 0; i < 64 * 128; i++)
            bad += ((DWORD *)(Out + 24))[i] != Ref[i];
        total += bad;
        n = *(DWORD *)(Out + 8); /* microseconds on the DSP */
        printf("clock level %lu: %.1f billion multiplications/s, %.3f MHz, %lu us (%lu ms with the call), %lu of 8192 results wrong\n", level[lv],
               n ? 500.0 * 64 * 256 * 128 / n / 1000 : 0.0, n ? (double)(((unsigned long long)*(DWORD *)(Out+16)<<32) | *(DWORD *)(Out+12))/n : 0.0, n, t, bad);
    }
    ZeroMemory(In, sizeof In);
    c->Handle = id, c->Method = 2; /* vector unit off */
    if (!DeviceIoControl(h, NPU_IOCTL_CALL, In, sizeof *c, Out, 8, &n, NULL) || n != 8 || *(DWORD *)Out) return 1;
    CloseHandle(h);
    printf(total ? "FAILED\n" : "GOOD\n");
    return total != 0;
}
