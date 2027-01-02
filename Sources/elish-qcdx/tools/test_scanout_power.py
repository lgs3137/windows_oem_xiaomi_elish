"""Exercise real scanout power code with mocked DPU registers and frame counters."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'scanout_power.h').read_text()
prefix = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef unsigned long ULONG;typedef int BOOLEAN,NTSTATUS;typedef void VOID;
typedef struct {long long QuadPart;}LARGE_INTEGER;
typedef struct {void* Mdss;}ELISH_DPU;
#define TRUE 1
#define FALSE 0
#define PASSIVE_LEVEL 0
#define KernelMode 0
#define STATUS_SUCCESS 0
#define STATUS_NOT_SUPPORTED -1
#define STATUS_IO_TIMEOUT -2
#define STATUS_INVALID_DEVICE_STATE -3
#define _ARM64_BARRIER_SY 0
#define __dsb(x) ((void)0)
static ULONG registers[0x85000/4],writes[16];static unsigned count,level,delays;
static int stuck;
static int KeGetCurrentIrql(void){return level;}
static ULONG RegR(void*p,ULONG o){(void)p;return registers[o/4];}
static void RegW(void*p,ULONG o,ULONG v){(void)p;if(count==16)exit(20);writes[count++]=o;registers[o/4]=v;}
static void KeDelayExecutionThread(int a,int b,LARGE_INTEGER*d){(void)a;(void)b;(void)d;++delays;
 if(stuck||registers[0x6b800/4])++registers[0x6b8ac/4];
 if(stuck||registers[0x6c000/4])++registers[0x6c0ac/4];}
static void check(int valid){if(!valid)exit(10);}
'''
suffix = r'''
int main(void){ELISH_DPU d={0};
 registers[0x6b800/4]=registers[0x6c000/4]=1;
 check(ScanPause(&d)==0&&g_ScanPaused&&count==2&&delays==2);
 check(registers[0x6b800/4]==0&&registers[0x6c000/4]==0);
 check(ScanPause(&d)==0&&count==2);ScanResume(&d);
 check(!g_ScanPaused&&count==4&&writes[2]==0x6c000&&writes[3]==0x6b800);
 ScanResume(&d);check(count==4);
 count=delays=0;stuck=1;check(ScanPause(&d)==STATUS_IO_TIMEOUT&&!g_ScanPaused);
 check(count==4&&registers[0x6b800/4]==1&&registers[0x6c000/4]==1);
 count=0;stuck=0;registers[0x6c000/4]=0;
 check(ScanPause(&d)==0&&g_ScanPaused);ScanResume(&d);
 check(registers[0x6b800/4]==1&&registers[0x6c000/4]==0);
 count=0;registers[0x6c000/4]=3;check(ScanPause(&d)==STATUS_NOT_SUPPORTED&&count==0);
 level=2;check(ScanPause(&d)==STATUS_INVALID_DEVICE_STATE&&count==0);
 puts("PASS dual DSI stop/resume, idempotence, counter timeout rollback, unknown state, IRQL guard");return 0;}
'''
with tempfile.TemporaryDirectory(prefix='elish-scanout-') as directory:
    path = Path(directory)
    (path/'scanout.c').write_text(prefix+source+suffix)
    subprocess.run(['x86_64-w64-mingw32-clang','-O1',str(path/'scanout.c'),'-o',str(path/'scanout.exe')],check=True)
    subprocess.run([str(path/'scanout.exe')],check=True,timeout=10)
