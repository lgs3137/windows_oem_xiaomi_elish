"""Execute the real request validator for old and extended RPC headers."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parent
s=(root/'pnp.c').read_text();s=s[s.index('static NTSTATUS Call('):s.index('static VOID OnIoctl(')]
prefix=r'''
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "npu.h"
typedef uint8_t u8;typedef uint32_t u32;typedef uint64_t u64;typedef int32_t s32;
typedef int BOOLEAN;typedef int NTSTATUS;typedef struct {u32 Handle[8];BOOLEAN Neural[8];} FILECTX;
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_BUFFER_TOO_SMALL -1
#define STATUS_INVALID_PARAMETER -2
#define STATUS_INVALID_DEVICE_REQUEST -3
#define STATUS_INVALID_BUFFER_SIZE -4
#define STATUS_DEVICE_NOT_READY -5
#define STATUS_INSUFFICIENT_RESOURCES -6
#define RtlCopyMemory memcpy
#define POOL_FLAG_PAGED 0
#define ELISH_TAG 0
static void *ExAllocatePool2(int f,size_t n,int t){(void)f;(void)t;return malloc(n);}
static void ExFreePoolWithTag(void*p,int t){(void)t;free(p);}
static BOOLEAN g_Quiet;static struct {int State,Calls;}g_Info={1,0};
static unsigned calls,method,inputs,outputs,timeout;static int records;
static void RecordResult(s32 rc){(void)rc;++records;}
static s32 cdsp_rpc_call(u32 h,u32 m,const u32 *len,u32 ni,u32 no,const u8 *in,u8 *out,u32 ms){
 (void)in;if(h!=123)exit(11);++calls;method=m;inputs=ni;outputs=no;timeout=ms;
 for(u32 i=ni;i<ni+no;++i){memset(out,0x5a,len[i]);out+=(len[i]+7u)&~7u;}return 0;
}
static void check(int x){if(!x)exit(10);}
'''
test=r'''
int main(void){
 _Static_assert(sizeof(NPU_CALL)==48,"legacy ABI");_Static_assert(sizeof(NPU_CALL_EX)==80,"extended ABI");
 FILECTX f={0};f.Handle[0]=123;u8 raw[256]={0},out[256]={0};size_t got=0;
 NPU_CALL *old=(NPU_CALL*)raw;old->Handle=1;old->Method=0;old->Inputs=1;old->Outputs=1;old->Length[0]=4;old->Length[1]=8;*(u32*)(raw+48)=4;
 check(Call(&f,raw,56,out,16,&got,FALSE)==0&&got==16&&calls==1&&timeout==10000);
 check(Call(&f,raw,47,out,16,&got,FALSE)==STATUS_BUFFER_TOO_SMALL);
 old->Method=29;check(Call(&f,raw,56,out,16,&got,FALSE)==STATUS_INVALID_PARAMETER);
 memset(raw,0,sizeof raw);NPU_CALL_EX *x=(NPU_CALL_EX*)raw;f.Neural[0]=TRUE;
 x->Handle=1;x->Method=29;x->Outputs=1;x->Length[0]=4;
 check(Call(&f,raw,80,out,16,&got,TRUE)==0&&got==16&&timeout==30000&&method==29);
 check(Call(&f,raw,80,out,16,&got,FALSE)==STATUS_INVALID_DEVICE_REQUEST);
 x->Inputs=16;x->Outputs=0;memset(x->Length,0,sizeof x->Length);
 check(Call(&f,raw,80,out,8,&got,TRUE)==0&&inputs==16&&outputs==0);
 x->Outputs=1;check(Call(&f,raw,80,out,8,&got,TRUE)==STATUS_INVALID_PARAMETER);x->Outputs=0;
 x->Inputs=2;x->Length[0]=NPU_POOL;x->Length[1]=1;
 check(Call(&f,raw,80,out,8,&got,TRUE)==STATUS_INVALID_BUFFER_SIZE);
 memset(x->Length,0,sizeof x->Length);x->Inputs=0;x->Method=128;
 check(Call(&f,raw,80,out,8,&got,TRUE)==STATUS_INVALID_PARAMETER);
 x->Method=29;x->Handle=9;check(Call(&f,raw,80,out,8,&got,TRUE)==STATUS_INVALID_PARAMETER);
 x->Handle=1;g_Quiet=TRUE;check(Call(&f,raw,80,out,8,&got,TRUE)==STATUS_DEVICE_NOT_READY);
 puts("PASS legacy 48-byte/8-argument ABI; extended 80-byte/16-argument NN ABI; module bounds, zero buffers, size/length limits");
}
'''
with tempfile.TemporaryDirectory(prefix='elish-rpc-abi-') as temp:
    p=Path(temp);(p/'test.c').write_text(prefix+s+test)
    subprocess.run(['x86_64-w64-mingw32-clang','-O1','-I',root,p/'test.c','-o',p/'test.exe'],check=True)
    subprocess.run([p/'test.exe'],check=True,timeout=10)
