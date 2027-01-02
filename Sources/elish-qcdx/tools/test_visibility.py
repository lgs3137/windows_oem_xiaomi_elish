"""Exercise the real visibility state machine without display hardware."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[1]
prefix=r'''
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
typedef uint32_t ULONG;typedef int32_t LONG;typedef int BOOLEAN;typedef void VOID;
#define TRUE 1
#define FALSE 0
#define ELISH_PITCH 6400u
static struct {ULONG BlackPa;} D={0x90000000};
static LONG g_Rgba,g_Pq,g_Ten;
static ULONG address,pitch,calls;
static LONG InterlockedExchange(LONG *p,LONG v){LONG old=*p;*p=v;return old;}
static void DpuFlip(void *d,ULONG a,ULONG s){(void)d;address=a;pitch=s;++calls;}
static void check(int v){if(!v)exit(10);}
'''
test=r'''
int main(void){
 check(!ScanoutBootHold(FALSE,TRUE,FALSE));
 check(ScanoutBootHold(TRUE,TRUE,FALSE));
 check(!ScanoutBootHold(TRUE,FALSE,TRUE));
 check(!ScanoutBootHold(TRUE,TRUE,FALSE));
 ScanoutPresent(0x40100000,6400,0,0,0,0);check(calls==1&&address==0x40100000);
 ScanoutVisibility(FALSE);check(address==D.BlackPa&&!g_Scanout.Valid&&!g_Pq&&!g_Ten);
 ULONG before=calls;
 ScanoutPresent(0x42100000,6656,1,1,1,1);
 ScanoutPresent(0x44100000,6912,2,1,1,1);
 check(calls==before&&address==D.BlackPa&&!g_Pq);
 ScanoutVisibility(TRUE);check(address==0x44100000&&pitch==6912&&g_Pq&&g_Ten&&g_Rgba);
 ScanoutVisibility(FALSE);
 ScanoutPresent(0x46100000,6400,3,1,1,1);
 ScanoutVisibility(FALSE);check(!g_Scanout.Valid);
 before=calls;ScanoutVisibility(TRUE);check(calls==before&&address==D.BlackPa);
 ScanoutPresent(0x48100000,6400,4,0,0,0);check(address==0x48100000&&!g_Pq&&!g_Ten);
 ScanoutBlank();check(!g_Scanout.Valid&&address==D.BlackPa);
 ScanoutVisibility(FALSE);ScanoutPresent(0x40100000,6400,0,1,1,1);
 ScanoutBlank();ScanoutVisibility(TRUE);check(address==D.BlackPa&&!g_Scanout.Valid);
 puts("PASS hidden flips stay black; restore latest complete format/address; repeated hide/plane disable invalidate retired surfaces");
}
'''
with tempfile.TemporaryDirectory(prefix='elish-visibility-') as temp:
    p=Path(temp);(p/'test.c').write_text(prefix+(root/'visibility.h').read_text()+test)
    subprocess.run(['x86_64-w64-mingw32-clang','-O2',p/'test.c','-o',p/'test.exe'],check=True)
    subprocess.run([p/'test.exe'],check=True,timeout=10)
