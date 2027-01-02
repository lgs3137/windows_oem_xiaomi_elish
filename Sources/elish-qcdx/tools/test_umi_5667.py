"""Run actual animation policy, registry default and power DDIs with kernel mocks."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'display.c').read_text(encoding='utf-8')


def function(name):
    match = re.search(r'^static [^\n]*\b' + name + r'\([^;]*?\)\s*\{', source, re.M)
    assert match, name
    depth = 1
    end = source.index('{', match.start()) + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[match.start():end] + chr(10)


prefix = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t ULONG, UINT; typedef uint64_t ULONG64; typedef int64_t LONG64;
typedef int32_t LONG, NTSTATUS; typedef int BOOLEAN; typedef void VOID; typedef void *PVOID;
#define TRUE 1
#define FALSE 0
#define L(...) ((void)0)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define NT_SUCCESS(s) ((s)>=0)
#define check(x) do {if(!(x)){printf("FAIL line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
static LONG64 g_Qf=1000000;
'''
policy = r'''
int main(void) {
    const ULONG f[]={0,19200,305000,400000,441600,587000,670000};
    SPEED_ANIMATION a={0}; ULONG low=0;
    check(!SpeedAnimation(&a,50000,1));
    check(!SpeedAnimation(&a,100001,2));
    check(!SpeedAnimation(&a,150000,3));
    check(SpeedAnimation(&a,200002,5));
    check(SpeedAnimation(&a,700001,5));
    check(!SpeedAnimation(&a,700002,5));
    a=(SPEED_ANIMATION){.SeenFlips=0xfffffffeu};
    check(SpeedAnimation(&a,100001,1)); /* counter wrap counts three */
    check(SpeedChoose(7,2,2,0,255,TRUE,f,&low)==6 && !low);
    check(SpeedChoose(7,2,2,0,254,TRUE,f,&low)==2);
    check(SpeedChoose(7,2,6,99,3,TRUE,f,&low)==3);
    check(SpeedChoose(7,2,6,0,1,TRUE,f,&low)==6);
    check(SpeedChoose(7,7,6,100,255,TRUE,f,&low)==6);
    check(SpeedChoose(0,0,0,100,255,TRUE,f,&low)==0);
    check(SpeedChoose(7,2,99,100,255,TRUE,f,&low)==99);
    for(int i=0;i<11;i++)check(SpeedChoose(7,2,6,0,255,FALSE,f,&low)==6);
    check(SpeedChoose(7,2,6,0,255,FALSE,f,&low)==2 && !low);
    check(SpeedChoose(7,2,2,99,255,FALSE,f,&low)==6);
    puts("PASS animation threshold/tail/wrap, automatic boost, fixed/measurement modes, downshift hysteresis, table bounds");
    return 0;
}
'''
ddi_prefix = r'''
typedef const void *IN_CONST_HANDLE; typedef void *PUNICODE_STRING, *HANDLE; typedef const void *PCWSTR;
typedef int OBJECT_ATTRIBUTES, UNICODE_STRING;
typedef struct {ULONG Type,DataLength,Data[1];} KEY_VALUE_PARTIAL_INFORMATION;
#define OBJ_CASE_INSENSITIVE 1
#define OBJ_KERNEL_HANDLE 2
#define KEY_READ 1
#define REG_DWORD 4
#define STATUS_SUCCESS 0
#define STATUS_OBJECT_NAME_NOT_FOUND -1
#define STATUS_INVALID_PARAMETER -4
#define STATUS_DEVICE_NOT_READY -5
#define STATUS_IO_TIMEOUT -6
#define InitializeObjectAttributes(a,b,c,d,e) ((void)0)
static NTSTATUS opened,queried; static ULONG kind=4,length=4,value=1;
static NTSTATUS ZwOpenKey(HANDLE *h,int r,OBJECT_ATTRIBUTES*a){return opened;}
static void RtlInitUnicodeString(UNICODE_STRING*n,PCWSTR v){}
static NTSTATUS ZwQueryValueKey(HANDLE h,UNICODE_STRING*n,int cls,void*b,ULONG size,ULONG*got){
    KEY_VALUE_PARTIAL_INFORMATION*v=b;v->Type=kind;v->DataLength=length;v->Data[0]=value;return queried;}
static void ZwClose(HANDLE h){}
#define KeyValuePartialInformation 0
typedef struct {LONG64 QuadPart;} LARGE_INTEGER;
static int g_DpuOk=1,g_Started=1,g_ScanPaused,g_Timer=1,g_VsyncOn=1,g_DisplayOff,g_LightWant=1,g_PanelOk=1,g_SpeedWake;
static ULONG g_PlanePq,g_ModePq; static unsigned kicks,cancels,arms,pauses,resumes,wakes;
static struct {void *Mdss;} D;
typedef struct {ULONG VidPnSourceId;BOOLEAN Visible;} DXGKARG_SETVIDPNSOURCEVISIBILITY;
typedef const DXGKARG_SETVIDPNSOURCEVISIBILITY *IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY;
static unsigned waits,latched=1,stuck;static NTSTATUS syncStatus;
static BOOLEAN VisibilitySync(PVOID p){(void)p;latched=0;return TRUE;}
static NTSTATUS Synchronize(PVOID d,BOOLEAN (*f)(PVOID),PVOID c,ULONG n,BOOLEAN *r){
    if(syncStatus<0)return syncStatus;*r=f(c);return 0;}
static struct {PVOID DeviceHandle;NTSTATUS (*DxgkCbSynchronizeExecution)(PVOID,BOOLEAN (*)(PVOID),PVOID,ULONG,BOOLEAN *);} K={0,Synchronize};
static BOOLEAN DpuLatched(void*p){return latched;}
#define PASSIVE_LEVEL 0
#define KernelMode 0
#define IO_NO_INCREMENT 0
#define InterlockedExchange(p,v) (*(p)=(v))
#define RtlZeroMemory(p,n) memset(p,0,n)
static int KeGetCurrentIrql(void){return 0;}
static ULONG RegR(void*p,ULONG offset){return 0;}
static void ScanResume(void*p){resumes++;g_ScanPaused=0;}
static NTSTATUS ScanPause(void*p){check(g_DisplayOff&&latched);pauses++;g_ScanPaused=1;return 0;}
static void KeDelayExecutionThread(int a,int b,LARGE_INTEGER*t){waits++;if(!g_ScanPaused&&!stuck)latched=1;}
static void ExCancelTimer(int t,void*p){cancels++;}
static void ExSetTimer(int t,int when,int period,void*p){arms++;}
static void KeSetEvent(int*e,int a,int b){wakes++;}
static void PanelKick(void){kicks++;}
typedef struct {void *hFunctionalVidPn;ULONG AffectedVidPnSourceId;} DXGKARG_COMMITVIDPN;
typedef struct {
    ULONG VidPnTargetId,InputFlags,OutputWireColorSpace;struct {ULONG Value;} SelectedWireFormat;
    struct {ULONG TargetId,ConnectionChangeId,ConnectionStatus;} TargetState;
    struct {ULONG Active,VidPnPathUpdates;} Input;ULONG OutputFlags;
} DXGK_SET_TIMING_PATH_INFO;
typedef struct {void *hFunctionalVidPn;UINT PathCount;DXGK_SET_TIMING_PATH_INFO *pSetTimingPathInfo;} TIMINGS,*IN_OUT_PDXGKARG_SETTIMINGSFROMVIDPN;
#define APIENTRY
#define D3DDDI_ID_ALL 0xffffffffu
#define D3DDDI_OUTPUT_WIRE_COLOR_SPACE_G2084_P2020 12
static NTSTATUS committed;
static NTSTATUS DCommit(IN_CONST_HANDLE h,DXGKARG_COMMITVIDPN*a){return committed;}
'''
ddi = r'''
int main(void){
    queried=STATUS_OBJECT_NAME_NOT_FOUND;check(ServiceFlag(NULL,NULL,TRUE));check(!ServiceFlag(NULL,NULL,FALSE));
    opened=-2;check(ServiceFlag(NULL,NULL,TRUE));opened=0;
    queried=0;value=0;check(!ServiceFlag(NULL,NULL,TRUE));value=1;check(ServiceFlag(NULL,NULL,TRUE));
    kind=1;check(!ServiceFlag(NULL,NULL,TRUE));kind=4;length=1;check(!ServiceFlag(NULL,NULL,TRUE));length=4;
    queried=-3;check(!ServiceFlag(NULL,NULL,TRUE));
    DXGK_SET_TIMING_PATH_INFO p={0};TIMINGS t={.PathCount=1,.pSetTimingPathInfo=&p};
    check(!DSetTimings(NULL,&t));check(g_DisplayOff&&g_ScanPaused&&!g_LightWant&&cancels==1&&kicks==1);
    p.Input.Active=1;p.OutputWireColorSpace=12;check(!DSetTimings(NULL,&t));
    check(!g_DisplayOff&&!g_ScanPaused&&g_LightWant&&arms==1&&g_ModePq==1);
    check(p.TargetState.ConnectionChangeId==1&&p.TargetState.ConnectionStatus==14);
    p.Input.Active=0;p.Input.VidPnPathUpdates=3;check(!DSetTimings(NULL,&t));
    check(g_DisplayOff&&!g_ModePq&&p.TargetState.ConnectionStatus==12);
    unsigned before=wakes;p.VidPnTargetId=1;check(!DSetTimings(NULL,&t));check(wakes==before);
    p.VidPnTargetId=0;t.hFunctionalVidPn=(void*)1;committed=-2;check(DSetTimings(NULL,&t)==-2);check(wakes==before);
    /* Real post-SetTimings hide must succeed without waiting on frozen timing. */
    DXGKARG_SETVIDPNSOURCEVISIBILITY hidden={0};unsigned delayed=waits;
    check(!DVisibility(NULL,&hidden)&&g_ScanPaused&&waits==delayed);
    DisplayPower(TRUE);stuck=1;unsigned stopped=pauses;
    DisplayPower(FALSE);check(!g_ScanPaused&&pauses==stopped); /* never stop before black latches */
    check(DVisibility(NULL,&hidden)==STATUS_IO_TIMEOUT);stuck=0;
    syncStatus=-7;check(DVisibility(NULL,&hidden)==-7);syncStatus=0;
    hidden.VidPnSourceId=1;check(DVisibility(NULL,&hidden)==STATUS_INVALID_PARAMETER);
    hidden.VidPnSourceId=0;g_DpuOk=0;check(DVisibility(NULL,&hidden)==STATUS_DEVICE_NOT_READY);
    puts("PASS HDR missing/zero/one/invalid defaults; inactive/active VidPn powers dual DSI, timer and backlight; removed path, foreign target and failed commit");
    puts("PASS black latches before scanout stop; repeated hidden callback skips frozen latch; failed black flush keeps scanout running");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='elish-5667-') as directory:
    path = Path(directory)
    for name, body in [('policy', prefix + (root / 'speed_policy.h').read_text() + policy),
                       ('ddi', prefix + ddi_prefix + function('ServiceFlag') + function('DVisibility') + function('DisplayPower') + function('DSetTimings') + ddi)]:
        src = path / (name + '.c')
        exe = path / (name + '.exe')
        src.write_text(body, encoding='utf-8')
        subprocess.run(['x86_64-w64-mingw32-clang', '-O1', str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=10)
