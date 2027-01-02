"""Run the actual capture loop with virtual time and mocked transport; no biometric data."""
from pathlib import Path
import subprocess
import tempfile

text = (Path(__file__).resolve().parents[1] / 'elish_device.c').read_text(encoding='utf-8')
capture = text[text.index('static NTSTATUS CaptureSensor('):text.index('VOID CaptureWork(WDFWORKITEM item)')]
prefix = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int NTSTATUS,BOOLEAN,KEVENT;
typedef unsigned long ULONG;
typedef uint64_t ULONGLONG;
typedef void *PVOID;
#define FALSE 0
#define TRUE 1
#define STATUS_SUCCESS 0
#define STATUS_CANCELLED -1
#define STATUS_DEVICE_PROTOCOL_ERROR -2
#define STATUS_IO_TIMEOUT -3
#define GOODIX_QSEE_TA_DEAD 900
#define GOODIX_QSEE_MATCH_FAIL_AND_RETRY 901
#define GOODIX_QSEE_FINGER_NOT_EXIST 902
#define GOODIX_QSEE_DUPLICATE_FINGER 903
#define NT_SUCCESS(x) ((x)>=0)
#define ELISH_FP_BOARD_IRQ 1
#define Executive 0
#define KernelMode 0
#define WaitAny 0
#define L(x) x
#define PowerTrace(stage,status) ((void)0)
struct goodix_qsee_irq_result{unsigned mask,finger_id,samples_remaining,status;};
typedef struct{int QueuePending;unsigned LastStatus;} GOODIX;
typedef struct{int NeedLift;} FPC;
typedef struct{struct{int Irq;}State;} BOARD;
typedef struct{int Cancel,DisplayOff,Enrolling,Matched,Finger,Reject,HasCapture,Remaining,Complete;
 KEVENT DisplayReady,CancelSeen;GOODIX Goodix;FPC Fpc;BOARD Board;unsigned Vendor;}ELISH_DEVICE_CONTEXT;
static NTSTATUS CaptureSensor(ELISH_DEVICE_CONTEXT* c);
static uint64_t now,finger_at;
static unsigned reads,closes,opens,waits;
static int scenario;
static ELISH_DEVICE_CONTEXT *current;
static uint64_t KeQueryInterruptTime(void){return now*10000;}
static int InterlockedCompareExchange(int*p,int v,int c){int o=*p;if(o==c)*p=v;return o;}
static void Delay(unsigned ms){now+=ms;if(now>2000000)exit(9);}
static int ElishGoodixAuthenticate(GOODIX*g){(void)g;return 0;}
static int ElishFpcArm(FPC*f,int v){(void)f;(void)v;return 0;}
static int ElishBoardCall(BOARD*b,unsigned op){(void)op;++reads;b->State.Irq=scenario==4||(current->Vendor==2&&now>=finger_at);
 if(scenario==2&&now>=1000)current->DisplayOff=1;return 0;}
static int ShutdownSensor(ELISH_DEVICE_CONTEXT*c){(void)c;++closes;return 0;}
static int StartSensor(ELISH_DEVICE_CONTEXT*c){(void)c;++opens;return 0;}
static int KeWaitForMultipleObjects(int n,PVOID*w,int a,int b,int c,int d,void*e,void*f){
 (void)n;(void)w;(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;
 ++waits;now+=600000;if(scenario==3)current->Cancel=1;else{current->DisplayOff=0;scenario=0;}return 0;}
static int ElishGoodixHandleIrq(GOODIX*g,struct goodix_qsee_irq_result*e,int*m){
 (void)g;memset(e,0,sizeof(*e));*m=now>=finger_at;if(scenario==4){e->mask=1;*m=0;}e->finger_id=7;return 0;}
static unsigned Reject(unsigned s){return s;}
static int ElishFpcCheckIrq(FPC*f,int lift,int*r){(void)f;(void)lift;*r=now>=finger_at;return 0;}
static int ElishFpcCapture(FPC*f,unsigned long*d){(void)f;*d=0;return 0;}
static void run(int s,unsigned vendor,int off,uint64_t finger){
 ELISH_DEVICE_CONTEXT c={0};c.Vendor=vendor;c.DisplayOff=off;current=&c;
 now=reads=closes=opens=waits=0;scenario=s;finger_at=finger;
 int result=CaptureSensor(&c);
 if(s==3){if(result!=STATUS_CANCELLED||reads||opens||waits!=1)exit(3);}
 else if(s==4){if(result!=STATUS_DEVICE_PROTOCOL_ERROR)exit(4);}
 else{if(result||now<finger||(vendor==1&&!c.Matched))exit(5);if(s==2&&(!closes||!opens||!waits))exit(6);}
 printf("PASS scenario=%d vendor=%u virtual_ms=%llu reads=%u waits=%u\n",s,vendor,(unsigned long long)now,reads,waits);
}
'''
suffix = 'int main(void){run(1,1,0,600000);run(1,2,0,180000);run(2,1,0,620000);run(3,1,1,999999);run(4,1,0,999999);return 0;}'
with tempfile.TemporaryDirectory(prefix='elish-capture-') as directory:
    path = Path(directory)
    (path/'capture.c').write_text(prefix+capture+suffix, encoding='utf-8')
    subprocess.run(['x86_64-w64-mingw32-clang','-O1',str(path/'capture.c'),'-o',str(path/'capture.exe')], check=True)
    subprocess.run([str(path/'capture.exe')], check=True, timeout=20)
