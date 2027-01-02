"""Validate K81 EDID and exercise the actual HDR/dual-pipe/ramp C functions."""
from pathlib import Path
import re, subprocess, tempfile
root=Path(__file__).resolve().parents[1]
def function(source,name):
    m=re.search(r'^static [^\n]*\b'+name+r'\([^;]*?\)\s*\{',source,re.M)
    assert m,name
    n=1; end=source.index('{',m.start())+1
    while n:
        n+=(source[end]=='{')-(source[end]=='}'); end+=1
    return source[m.start():end]+chr(10)
edid=bytes(int(x,16) for x in re.findall(r'0x([0-9a-f]{2})\b',(root/'edid.h').read_text().split('= {')[1]))
assert len(edid)==256 and edid[:8]==bytes.fromhex('00ffffffffffff00')
assert all(sum(edid[i:i+128])%256==0 for i in [0,128])
d=edid[54:72]
assert (d[2]|(d[4]&0xf0)<<4,d[5]|(d[7]&0xf0)<<4)==(1600,2560)
clock=int.from_bytes(d[:2],'little')*10000
assert abs(clock/1746/2758-120)<.01
assert edid[128:140]==bytes([2,3,15,0,0xe3,5,0x80,0,0xe6,6,5,1])
prefix=r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t UCHAR; typedef uint16_t USHORT; typedef uint32_t ULONG;
typedef uint64_t ULONG64; typedef int32_t LONG; typedef int64_t LONGLONG; typedef int64_t LONG64; typedef void VOID; typedef int BOOLEAN;
typedef ULONG *PULONG; typedef struct {UCHAR *Mdss;} ELISH_DPU;
#define TRUE 1
#define FALSE 0
#define min(a,b) ((a)<(b)?(a):(b))
#define max(a,b) ((a)>(b)?(a):(b))
#define WRITE_REGISTER_ULONG(p,v) (*(p)=(v))
#define RtlCopyMemory memcpy
#define REG_FORMAT 0x5030u
#define REG_SRC0 0x5014u
#define REG_STRIDE 0x5024u
#define REG_FLUSH 0x2018u
#define _ARM64_BARRIER_SY 0
#define __dsb(x) ((void)0)
#define KeMemoryBarrier() __sync_synchronize()
static ULONG regs[0x85000/4];
static ULONG RegR(UCHAR *b,ULONG o){return *(ULONG *)(b+o);}
static void RegW(UCHAR *b,ULONG o,ULONG v){*(ULONG *)(b+o)=v;}
static void DpuOrder(ELISH_DPU *d){(void)d;}
static void check(int ok){if(!ok)exit(10);}
typedef int KIRQL;static int g_ColorLock;
static void KeAcquireSpinLock(int *l,KIRQL *q){check(!*l);*l=1;*q=0;}
static void KeReleaseSpinLock(int *l,KIRQL q){(void)q;check(*l);*l=0;}
static LONG InterlockedIncrement(volatile LONG *p){return ++*p;}
#define ONCE(n) if(1)
#define L(...) ((void)0)
typedef struct {float Red,Green,Blue;} D3DDDI_DXGI_RGB;
typedef struct {float ColorMatrix3x4[3][4],ScalarMultiplier;D3DDDI_DXGI_RGB LookupTable1D[4096];} D3DKMDT_3x4_COLORSPACE_TRANSFORM;
typedef struct {int Type;union {void *pRaw;USHORT *pRgb256x3x16;} Data;} D3DKMDT_GAMMA_RAMP;
enum {D3DDDI_GAMMARAMP_UNINITIALIZED,D3DDDI_GAMMARAMP_DEFAULT,D3DDDI_GAMMARAMP_RGB256x3x16,D3DDDI_GAMMARAMP_MATRIX_3x4};
'''
test=r'''
int main(void){
 float f; ULONG b=0x3f800000; memcpy(&f,&b,4); check(ColorQ16(&f)==65536);
 b=0xbf000000;memcpy(&f,&b,4);check(ColorQ16(&f)==-32768);
 b=0x7fc00001;memcpy(&f,&b,4);check(ColorQ16(&f)==0);
 b=0x7f800000;memcpy(&f,&b,4);check(ColorQ16(&f)==0);
 for(ULONG i=1;i<256;++i)check(kPqToLinear[i]>=kPqToLinear[i-1]);
 for(ULONG i=0;i<=256;++i)check(abs((int)ColorEncode(kGamma22[i])-(int)i*128)<=256);
 D3DKMDT_GAMMA_RAMP ramp={D3DDDI_GAMMARAMP_DEFAULT,{0}};
 SetRamp(&ramp);SetRamp(&ramp);check(g_ColorSeq==0);
 USHORT rgb[768];for(ULONG i=0;i<768;++i)rgb[i]=65535;
 ramp.Type=D3DDDI_GAMMARAMP_RGB256x3x16;ramp.Data.pRgb256x3x16=rgb;
 SetRamp(&ramp);check(g_ColorSeq==0);
 rgb[767]=32767;SetRamp(&ramp);check(g_ColorSeq==2&&g_WantEnc[2]==16384);
 SetRamp(&ramp);check(g_ColorSeq==2);
 ramp.Type=D3DDDI_GAMMARAMP_DEFAULT;SetRamp(&ramp);check(g_ColorSeq==4);
 SetRamp(&ramp);check(g_ColorSeq==4);g_ColorSeq=0;
 check(kPqToLinear[128]>850&&kPqToLinear[128]<1000);
 ELISH_DPU d={(UCHAR *)regs};
 DspPrepareHdr(d.Mdss);check(g_HdrLutLoads==1);
 check(!regs[DSPP(0)/4]&&!regs[DSPP(1)/4]);
 check(!regs[(DSPP(0)+0x17c0)/4]&&!regs[(DSPP(1)+0x17c0)/4]);
 DspPrepareHdr(d.Mdss);check(g_HdrLutLoads==1);
 g_Pq=1;g_Ten=1;
 DpuFlip(&d,0x40100000,6400);
 check((regs[0x5030/4]&(1<<14))&&(regs[0x7030/4]&(1<<14)));
 check(regs[0x5014/4]==0x40100000&&regs[0x7014/4]==0x40100000);
 check(regs[0x5024/4]==6400&&regs[0x7024/4]==6400);
 check(regs[DSPP(0)/4]==1&&regs[DSPP(1)/4]==1);
 check(regs[(DSPP(0)+0x17c0)/4]==3&&regs[(DSPP(1)+0x17c0)/4]==3);
 check((regs[REG_FLUSH/4]&FLUSH_DSPP)==FLUSH_DSPP);
 g_WantEnc[2]=0x4000;g_WantLin[2]=0x2000;g_ColorSeq=2;
 DpuFlip(&d,0x40200000,6656);check(g_ColorDone==2);
 check(g_HdrLutLoads==1&&g_HdrTransitions==1&&g_HdrGainUpdates==1);
 check(regs[(DSPP(0)+0x1700)/4]==1&&regs[(DSPP(1)+0x1700)/4]==1);
 g_Pq=0;g_Ten=0;DpuFlip(&d,0x9c000000,6400);
 check(!(regs[0x5030/4]&(1<<14))&&!(regs[0x7030/4]&(1<<14)));
 check(!regs[DSPP(0)/4]&&!regs[DSPP(1)/4]);
 check(!regs[(DSPP(0)+0x17c0)/4]&&!regs[(DSPP(1)+0x17c0)/4]);
 check(regs[(DSPP(0)+0x1700)/4]==1); /* night light survives HDR off */
 g_WantEnc[2]=g_WantLin[2]=0x8000;g_ColorSeq=4;DpuFlip(&d,0x9c000000,6400);
 check(!regs[(DSPP(0)+0x1700)/4]&&!regs[(DSPP(1)+0x1700)/4]);
 g_Pq=1;g_Ten=1;DpuFlip(&d,0x40300000,6400);
 check(g_HdrLutLoads==1&&g_HdrTransitions==3);
 puts("PASS actual HDR/SDR dual-pipe transitions, night-light preservation, fixed-point gamma, EDID checksums/timings");
}
'''
source=prefix+(root/'hdr.h').read_text()+function((root/'color_ramp.h').read_text(),'ColorQ16')+(root/'gamma22.h').read_text()+function((root/'color_ramp.h').read_text(),'ColorEncode')+function((root/'color_ramp.h').read_text(),'SetRamp')+function((root/'dpu.h').read_text(),'DpuFlip')+test
with tempfile.TemporaryDirectory(prefix='elish-hdr-') as tmp:
    p=Path(tmp);(p/'test.c').write_text(source)
    subprocess.run(['x86_64-w64-mingw32-clang','-O1',str(p/'test.c'),'-o',str(p/'test.exe')],check=True)
    subprocess.run([str(p/'test.exe')],check=True,timeout=10)
