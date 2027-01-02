/* Called under the display interrupt synchronization used for source flips.
 * Mode-set code can hide a source before freeing its primary. Keep a stable
 * black scanout until visibility is restored, even if new hidden flips arrive. */
#pragma once
typedef struct {
    ULONG Address,Stride,Window;
    LONG Rgba,Pq,Ten;
    BOOLEAN Valid;
} ELISH_SCANOUT;
static ELISH_SCANOUT g_Scanout;
static BOOLEAN g_SourceVisible=TRUE;
static BOOLEAN g_HdrSynced;
/* The initial immediate 10-bit shared primary can contain the raw 8-bit
 * boot-picture copy. Keep black until DWM submits its first scheduled frame.
 * Once HDR has presented, immediate flips retain their normal semantics. */
static BOOLEAN ScanoutBootHold(BOOLEAN ten,BOOLEAN immediate,BOOLEAN scheduled)
{
    if (ten && scheduled) g_HdrSynced=TRUE;
    return ten && immediate && !g_HdrSynced;
}
static VOID ScanoutProgram(ULONG address,ULONG pitch,LONG rgba,LONG pq,LONG ten)
{
    InterlockedExchange(&g_Rgba,rgba);
    InterlockedExchange(&g_Pq,pq);
    InterlockedExchange(&g_Ten,ten);
    DpuFlip(&D,address,pitch);
}
static VOID ScanoutPresent(ULONG address,ULONG pitch,ULONG window,LONG rgba,LONG pq,LONG ten)
{
    g_Scanout.Address=address;g_Scanout.Stride=pitch;g_Scanout.Window=window;
    g_Scanout.Rgba=rgba;g_Scanout.Pq=pq;g_Scanout.Ten=ten;g_Scanout.Valid=TRUE;
    if (g_SourceVisible) ScanoutProgram(address,pitch,rgba,pq,ten);
}
static VOID ScanoutInvalidate(VOID) { g_Scanout.Valid=FALSE; }
static VOID ScanoutBlank(VOID)
{
    ScanoutInvalidate();
    ScanoutProgram(D.BlackPa,ELISH_PITCH,0,0,0);
}
static VOID ScanoutVisibility(BOOLEAN visible)
{
    if (visible && g_SourceVisible) return;
    g_SourceVisible=visible;
    if (!visible) {
        ScanoutBlank();
    } else if (g_Scanout.Valid) {
        ScanoutProgram(g_Scanout.Address,g_Scanout.Stride,g_Scanout.Rgba,g_Scanout.Pq,g_Scanout.Ten);
    }
}
