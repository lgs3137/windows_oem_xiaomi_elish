"""Run the real GPIO recovery helper against mapped register mocks."""
from pathlib import Path
import subprocess
import tempfile

header = Path(__file__).resolve().parents[1] / 'keyboard_reset.h'
prefix = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef void VOID;
typedef int NTSTATUS;
typedef unsigned long ULONG,*PULONG;
typedef unsigned char *PUCHAR;
typedef struct{int64_t QuadPart;} PHYSICAL_ADDRESS,LARGE_INTEGER;
#define PASSIVE_LEVEL 0
#define STATUS_SUCCESS 0
#define STATUS_NOT_SUPPORTED -1
#define STATUS_INVALID_DEVICE_STATE -2
#define STATUS_INSUFFICIENT_RESOURCES -3
#define STATUS_IO_DEVICE_ERROR -4
#define MAXULONG 0xfffffffful
#define PAGE_SIZE 4096
#define PAGE_READWRITE 1
#define PAGE_READONLY 2
#define PAGE_NOCACHE 4
#define KernelMode 0
#define FALSE 0
#define ElishKeyboardTrace(stage,value) ((void)0)
static ULONG reset[3],power[2];
static unsigned maps,unmaps,writes,delays;
static int irql,fail;
static int KeGetCurrentIrql(void){return irql;}
static PUCHAR MmMapIoSpaceEx(PHYSICAL_ADDRESS a,unsigned n,unsigned f){
 (void)f;if(n!=4096)exit(10);++maps;if(fail==(int)maps)return NULL;
 if(a.QuadPart==0x0f18d000)return (PUCHAR)reset;
 if(a.QuadPart==0x0f57f000)return (PUCHAR)power;
 exit(11);
}
static void MmUnmapIoSpace(PUCHAR p,unsigned n){(void)p;(void)n;++unmaps;}
static ULONG READ_REGISTER_ULONG(PULONG p){return *p;}
static void WRITE_REGISTER_ULONG(PULONG p,ULONG v){
 if(p!=&reset[1]||((writes==0)?(v&2)!=0:(v&2)==0))exit(12);
 *p=v;++writes;
}
static void KeDelayExecutionThread(int a,int b,LARGE_INTEGER*t){
 (void)a;(void)b;if(t->QuadPart!=-1500000||reset[1]&2)exit(13);++delays;
}
'''
suffix = r'''
int main(void){
 for(int s=0;s<8;s++){
  reset[0]=0x203;reset[1]=3;reset[2]=0;power[0]=0x203;power[1]=3;
  maps=unmaps=writes=delays=0;irql=fail=0;
  if(s==1)reset[0]=0x207; /* peripheral mux */
  if(s==2)power[1]=0; /* not powered */
  if(s==3)reset[2]=1; /* interrupt owned */
  if(s==4)reset[0]=MAXULONG;
  if(s==5)irql=2;
  if(s==6)fail=2;
  if(s==7)reset[1]=0; /* reset already asserted */
  int result=ElishKeyboardResetMcu();
  if(s==0){if(result||writes!=2||delays!=1||reset[1]!=3)exit(20);}
  else if(result==0||writes||delays)exit(21);
  if(unmaps!=maps-(fail?1:0))exit(22);
  printf("PASS MCU guard scenario=%d writes=%u\n",s,writes);
 }
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='elish-keyboard-') as directory:
    path = Path(directory)
    (path/'reset.c').write_text(prefix+header.read_text(encoding='utf-8')+suffix, encoding='utf-8')
    subprocess.run(['x86_64-w64-mingw32-clang', '-O1', str(path/'reset.c'), '-o', str(path/'reset.exe')], check=True)
    subprocess.run([str(path/'reset.exe')], check=True, timeout=10)
