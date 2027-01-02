"""Execute actual RPC wait and scalar packing code with a deterministic clock."""
from pathlib import Path
import subprocess, tempfile
here=Path(__file__).resolve().parent
source=(here/'cdsp_rpc.c').read_text()
wait=source[source.index('static s32 frpc_invoke_sync('):source.index('static void submit_next2(')]
call=source[source.index('s32 cdsp_rpc_call('):source.index('s32 cdsp_rpc_close(')]
prefix=r'''
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "npu.h"
typedef uint8_t u8;typedef uint32_t u32;typedef uint64_t u64;typedef int32_t s32;typedef int BOOLEAN;
#define FALSE 0
#define FRPC_BUF_SZ 131072u
#define RtlCopyMemory memcpy
#define RtlZeroMemory memset_zero
static void memset_zero(void*p,size_t n){memset(p,0,n);}
typedef struct{void*ptr;u32 len;u64 pa;}FRPC_ARG;
typedef struct{u64 pv,len;}FASTRPC_REMOTE_BUF;
static u8 data[FRPC_BUF_SZ],pool[NPU_POOL];
static u8 *g_ctl_va=data,*g_frpc_va=data,*g_pool=pool;
static u64 g_ctl_dma,g_frpc_dma,g_pool_pa=0x10000000;
static BOOLEAN g_rsp_got;static u64 g_rsp_ctx;static s32 g_rsp_val;
static u64 now,reply;static unsigned spins,sleeps,captured;
static u64 elish_now_us(void){return now;}
static void KeStallExecutionProcessor(u32 us){if(us>20)exit(2);now+=us;spins++;}
static void elish_sleep_ms(u32 ms){now+=ms*1000;sleeps++;}
static void elish_slpi_pump(void){}
static void cdsp_rpc_poll(void){if(now>=reply){g_rsp_got=1;g_rsp_ctx=42;}}
static int frpc_submit_async(BOOLEAN k,u32 h,u32 sc,FRPC_ARG*a,u32 ni,u32 no,u64*ctx){
 (void)k;(void)h;(void)a;(void)ni;(void)no;captured=sc;*ctx=42;return 1;
}
static void elish_dsb(void){}
static void ActivePages(u32 n,void*p){(void)n;(void)p;}
static void diag(void){}
#define elish_log(...) ((void)0)
static void check(int ok){if(!ok)exit(10);}
static void reset(u64 after){now=0;reply=after;spins=sleeps=0;}
'''
test=r'''
int main(void){
 reset(1000);check(frpc_invoke_sync(0,9,0,0,0,0,100)==0&&spins==50&&sleeps==0);
 reset(35000);check(frpc_invoke_sync(0,9,0,0,0,0,100)==0&&spins==1500&&sleeps==5);
 reset(100000);check(frpc_invoke_sync(0,9,0,0,0,0,2)==-4&&spins==100&&sleeps==0);
 u32 len[16]={0};reset(0);
 check(cdsp_rpc_call(9,70,len,0,0,0,0,100)==0&&(captured>>24)==31);
 check(cdsp_rpc_call(9,29,len,0,0,0,0,100)==0&&(captured>>24)==29);
 check(cdsp_rpc_call(9,128,len,0,0,0,0,100)==NPU_E_SIZE);
 check(cdsp_rpc_call(9,29,len,16,1,0,0,100)==NPU_E_SIZE);
 puts("PASS actual RPC wait: short response avoids timer tick; polling bounded to 30 ms; timeout; extended method packing");
}
'''
with tempfile.TemporaryDirectory(prefix='elish-rpc-wait-') as tmp:
    p=Path(tmp);(p/'test.c').write_text(prefix+wait+call+test)
    subprocess.run(['x86_64-w64-mingw32-clang','-O1','-I',here,p/'test.c','-o',p/'test.exe'],check=True)
    subprocess.run([p/'test.exe'],check=True,timeout=10)
