/* Fixed-point night-light handling. No floating-point instructions in DXGK callbacks.
 * Matrix input is IEEE754 from Windows; decode bits into signed Q16.
 * Only white gains are implemented, matching the upstream night-light approximation. */
#pragma once
static KSPIN_LOCK g_ColorLock;
static LONG ColorQ16(const float *p)
{
    ULONG b; RtlCopyMemory(&b,p,4);
    ULONG exp=(b>>23)&255;
    if (!exp || exp==255) return 0;
    LONG shift=(LONG)exp-127-7;
    ULONG64 v=(b&0x7fffff)|0x800000;
    if (shift>16) v=16*65536;
    else if (shift>=0) v=min(v<<shift,16*65536ull);
    else v=shift < -31 ? 0 : v>>-shift;
    return b>>31 ? -(LONG)v : (LONG)v;
}
/* Generated gamma 2.2 knots, Q15; binary search gives its inverse. */
#include "gamma22.h"
static ULONG ColorEncode(ULONG lin)
{
    ULONG lo=0,hi=256;
    while (lo<hi) { ULONG m=(lo+hi)/2; if (kGamma22[m]<lin) lo=m+1; else hi=m; }
    return lo*128;
}
static VOID SetRamp(const D3DKMDT_GAMMA_RAMP *g)
{
    ULONG enc[3],lin[3]; KIRQL q;
    if (!g || g->Type==D3DDDI_GAMMARAMP_UNINITIALIZED) return;
    if (g->Type==D3DDDI_GAMMARAMP_MATRIX_3x4 && g->Data.pRaw) {
        const D3DKMDT_3x4_COLORSPACE_TRANSFORM *m=g->Data.pRaw;
        for (ULONG i=0;i<3;++i) {
            LONG64 white=0;
            for (ULONG j=0;j<4;++j) white+=ColorQ16(&m->ColorMatrix3x4[i][j]);
            white=(white*ColorQ16(&m->ScalarMultiplier))>>16;
            ULONG index=(ULONG)(min(max(white,0),65536)*4095/65536);
            const D3DDDI_DXGI_RGB *v=&m->LookupTable1D[index];
            LONG l=ColorQ16(i==0 ? &v->Red : i==1 ? &v->Green : &v->Blue);
            lin[i]=(ULONG)min(max(l,0),65536)/2; enc[i]=ColorEncode(lin[i]);
        }
    } else if (g->Type==D3DDDI_GAMMARAMP_DEFAULT ||
               (g->Type==D3DDDI_GAMMARAMP_RGB256x3x16 && g->Data.pRgb256x3x16)) {
        const USHORT *r=(const USHORT *)g->Data.pRgb256x3x16;
        for (ULONG i=0;i<3;++i) {
            enc[i]=g->Type==D3DDDI_GAMMARAMP_DEFAULT ? 32768 : ((ULONG)r[i*256+255]*32768+32767)/65535;
            lin[i]=kGamma22[min((enc[i]+64)/128,256)];
        }
    } else return;
    KeAcquireSpinLock(&g_ColorLock,&q);
    BOOLEAN changed=FALSE;
    for (ULONG i=0;i<3;++i)
        if (g_WantEnc[i]!=enc[i] || g_WantLin[i]!=lin[i]) changed=TRUE;
    if (!changed) { KeReleaseSpinLock(&g_ColorLock,q); return; }
    InterlockedIncrement(&g_ColorSeq);
    for (ULONG i=0;i<3;++i) { g_WantEnc[i]=enc[i]; g_WantLin[i]=lin[i]; }
    KeMemoryBarrier(); InterlockedIncrement(&g_ColorSeq);
    KeReleaseSpinLock(&g_ColorLock,q);
    { ONCE(20) L("colour gains encoded=%u/%u/%u linear=%u/%u/%u",enc[0],enc[1],enc[2],lin[0],lin[1],lin[2]); }
}
