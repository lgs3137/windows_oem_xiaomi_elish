"""Qualcomm 5646 call sites and their original targets in the upstream helper."""
SITES = {
    b'S_34EAF0': (0x34FB60, 0x3F3000),
    b'S_34E550': (0x34FB8C, 0x3F3AF4),
    b'S_350FB0': (0x3515A4, 0x3F3BB4),
    b'S_34C260': (0x3459F4, 0x3F3C74),
    b'S_353670': (0x34F9C0, 0x3F3D34),
    b'S_Secure': (0x34F57C, 0x3F3DF4),
}


def bl(pc, target):
    delta = target - pc
    assert delta % 4 == 0 and -(1 << 27) <= delta < (1 << 27)
    return 0x94000000 | ((delta >> 2) & 0x3ffffff)
