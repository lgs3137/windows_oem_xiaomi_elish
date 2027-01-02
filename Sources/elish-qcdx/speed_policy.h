/* elish 5661 animation boost, with elish's fixed-step/measurement semantics. */
#pragma once
typedef struct {
    ULONG SeenFlips, WindowFlips;
    LONG64 Window, BoostEnd;
} SPEED_ANIMATION;

static BOOLEAN SpeedAnimation(SPEED_ANIMATION *s, LONG64 q, ULONG flips)
{
    s->WindowFlips += flips - s->SeenFlips; /* unsigned wrap is intentional */
    s->SeenFlips = flips;
    if (q - s->Window > g_Qf / 10) {
        if (s->WindowFlips >= 3) s->BoostEnd = q + g_Qf / 2;
        s->WindowFlips = 0;
        s->Window = q;
    }
    return q < s->BoostEnd;
}

static ULONG SpeedChoose(ULONG n, ULONG least, ULONG cur, ULONG load,
                         ULONG setting, BOOLEAN boost, const ULONG *f, ULONG *low)
{
    if (least >= n || cur >= n) return cur;
    if (setting == 255) {
        if (boost) { *low = 0; return n - 1; }
        ULONG need = load > 85 ? f[n - 1] : (ULONG)((ULONG64)f[cur] * load / 70);
        ULONG want;
        for (want = least; want < n - 1 && f[want] < need; ++want) ;
        if (want < cur && ++*low < 12) return cur;
        *low = 0;
        return want;
    }
    return setting < n && setting >= least ? setting : cur;
}
