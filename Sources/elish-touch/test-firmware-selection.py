"""Execute the production BringUp function with mocked SPI/file I/O (no hardware writes)."""
from pathlib import Path
import subprocess
import tempfile

source = Path(__file__).with_name('elish-touch.c')
text = source.read_text(encoding='utf-8')
bringup = text.split('static VOID BringUp(PDEV_CTX c)\n{', 1)[1].split('\nNTSTATUS NtD0Entry(', 1)[0]
harness = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "Mu-Silicium/Platforms/Xiaomi/elishPkg/Include/ElishTouchPanel.h"
typedef void VOID;
typedef const wchar_t *PCWSTR;
typedef unsigned char UCHAR;
typedef unsigned int ULONG;
typedef unsigned short USHORT;
typedef int NTSTATUS;
typedef char CHAR;
typedef struct {
    int fwOk, initLogged, inited;
    UCHAR *fwCache;
    ULONG fwCacheLen, panelVendor, absX, absY, lastFingers, logBudget, deadPolls;
    UCHAR down[10];
} DEV_CTX, *PDEV_CTX;
#define FALSE 0
#define TRUE 1
#define NT_SUCCESS(s) ((s) >= 0)
#define LOG(...) ((void)0)
#define EVENT_BUF_ADDR 0x02fe00
#define EV_FWINFO 0x78
#define RESET_STATE_REK 0xa1
#define RtlZeroMemory memset_zero
static void memset_zero(void *p, size_t n) { memset(p, 0, n); }
static void DiagLog(const char *s) { (void)s; }
static int RtlStringCbPrintfA(char *s, size_t n, const char *fmt, ...) {
    va_list a; va_start(a,fmt); int r=vsnprintf(s,n,fmt,a); va_end(a); return r;
}
static unsigned loads, downloads, freed, loadedVendor, downloadedVendor;
static int loadFailure, downloadFailure;
static NTSTATUS GeniInit(PDEV_CTX c) { (void)c; return 0; }
static NTSTATUS NvtRead(PDEV_CTX c, ULONG a, UCHAR *b, ULONG n) {
    (void)c; (void)a; memset(b,0,n);
    if(n==38) { b[0]=0x1a; b[1]=0xe5; b[4]=6; b[5]=0x40; b[6]=10; }
    return 0;
}
static NTSTATUS CheckResetState(PDEV_CTX c, unsigned want, unsigned tries) {
    (void)c; (void)want; (void)tries; return 0;
}
static NTSTATUS LoadFile(PCWSTR path, UCHAR **fw, ULONG *len) {
    const wchar_t *one=L"\\SystemRoot\\System32\\drivers\\novatek_nt36523_fw01.bin";
    const wchar_t *two=L"\\SystemRoot\\System32\\drivers\\novatek_nt36523_fw02.bin";
    loads++;
    loadedVendor = wcscmp(path,one)==0 ? 1 : wcscmp(path,two)==0 ? 2 : 0;
    assert(loadedVendor != 0);
    if(loadFailure) return -1;
    *fw=malloc(1); assert(*fw); **fw=(UCHAR)loadedVendor; *len=1; return 0;
}
static NTSTATUS Download(PDEV_CTX c, const UCHAR *fw, ULONG len) {
    (void)c; assert(len==1); downloads++; downloadedVendor=*fw;
    return downloadFailure ? -1 : 0;
}
static void ExFreePool(void *p) { freed++; free(p); }
#include "bringup.inc"
static DEV_CTX setup(unsigned vendor) {
    DEV_CTX c={0}; c.panelVendor=vendor;
    loads=downloads=freed=loadedVendor=downloadedVendor=0;
    loadFailure=downloadFailure=0; return c;
}
int main(void) {
    DEV_CTX c;
    for(unsigned vendor=1; vendor<=2; vendor++) {
        c=setup(vendor); BringUp(&c);
        assert(c.fwOk && loads==1 && downloads==1 && loadedVendor==vendor && downloadedVendor==vendor);
        BringUp(&c); // D0/display wake/watchdog recovery must reuse the same cached image.
        assert(c.fwOk && loads==1 && downloads==2 && downloadedVendor==vendor);
        ExFreePool(c.fwCache);
        c=setup(vendor); loadFailure=1; BringUp(&c);
        assert(!c.fwOk && loads==1 && downloads==0 && loadedVendor==vendor && !c.fwCache);
        c=setup(vendor); downloadFailure=1; BringUp(&c);
        assert(!c.fwOk && loads==1 && downloads==1 && loadedVendor==vendor && freed==1 && !c.fwCache);
    }
    c=setup(0); BringUp(&c); assert(!c.fwOk && loads==0 && downloads==0);
    ELISH_TOUCH_PANEL p={1,sizeof(p),2,38,0,0};
    assert(ElishPanelFirmwareVendor(&p,sizeof(p))==2);
    assert(ElishPanelFirmwareVendor(&p,0)==1);
    puts("firmware selection: production BringUp chooses exact CSOT/BOE file, caches same vendor, never falls through on failure; default CSOT passed");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='elish-touch-test-') as work:
    work = Path(work)
    (work / 'bringup.inc').write_text('static VOID BringUp(PDEV_CTX c)\n{' + bringup, encoding='utf-8')
    (work / 'test.c').write_text(harness, encoding='utf-8')
    binary = work / 'test.exe'
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(source.parents[2]),
                    str(work / 'test.c'), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
