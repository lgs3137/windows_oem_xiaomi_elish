"""Validate the real standby governor decision and vendor lock boundary."""
from pathlib import Path
import subprocess
import tempfile
source = (Path(__file__).resolve().parents[1]/'gpu_restart.h').read_text(encoding='utf-8')
function = source[source.index('static VOID SpeedStandby('):source.index('static VOID SpeedThread(')]
prefix = r'''
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
typedef void VOID;
typedef unsigned char *PUCHAR;
typedef unsigned long ULONG;
typedef int BOOLEAN;
typedef void *PKMUTEX;
#define Executive 0
#define KernelMode 0
#define FALSE 0
#define DEV32(o) (*(volatile ULONG *)(dev + (o)))
#define L(...) ((void)0)
static unsigned g_Step=255,g_DisplayOff=1,g_Started=1,calls,locked;
static unsigned char adapter[0x2000];
static void KeWaitForSingleObject(void *p,int a,int b,int c,void*d){
 (void)p;(void)a;(void)b;(void)c;(void)d;if(locked)exit(10);locked=1;}
static void KeReleaseMutex(PKMUTEX p,int wait){(void)p;(void)wait;if(!locked)exit(11);locked=0;}
static ULONG ask(PUCHAR d,ULONG step,ULONG cx,ULONG bw,ULONG zero){
 if(locked||d!=adapter||step!=2||cx!=77||bw!=88||zero)exit(12);++calls;return 1;}
'''
suffix = r'''
int main(void){
 PUCHAR dev=adapter;
 for(unsigned scenario=0;scenario<8;scenario++){
  g_Step=255;g_DisplayOff=g_Started=1;calls=locked=0;
  DEV32(0x13f0)=0;DEV32(0x1988)=9;DEV32(0x198c)=77;DEV32(0x1990)=88;
  unsigned least=2;
  if(scenario==1)g_DisplayOff=0;
  if(scenario==2)g_Started=0;
  if(scenario==3)DEV32(0x13f0)=1;
  if(scenario==4)DEV32(0x1988)=2;
  if(scenario==5)DEV32(0x1988)=99;
  if(scenario==6)g_Step=254;
  if(scenario==7)least=10;
  SpeedStandby(dev,10,least,ask);
  if(locked||calls!=(scenario==0))exit(20);
  printf("PASS standby scenario=%u calls=%u\n",scenario,calls);
 }
 return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='elish-standby-') as directory:
    path=Path(directory)
    (path/'speed.c').write_text(prefix+function+suffix,encoding='utf-8')
    subprocess.run(['x86_64-w64-mingw32-clang','-O1',str(path/'speed.c'),'-o',str(path/'speed.exe')],check=True)
    subprocess.run([str(path/'speed.exe')],check=True,timeout=10)
