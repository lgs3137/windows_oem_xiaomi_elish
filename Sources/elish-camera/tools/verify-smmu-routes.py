"""Report camera SID coverage from a complete, read-only InspectStreams log."""

import argparse
import re
from pathlib import Path


PROFILES = {
    "AndroidIfe1": (0x800, 0x840, 0xC00, 0xC40),
    "LinuxIfe": (0x800, 0x801, 0x840, 0x841, 0xC00, 0xC01, 0xC40, 0xC41),
    "KonaHlos": (0x840, 0x860, 0xA40, 0xA60, 0xC40, 0xC60, 0xE40, 0xE60),
}
CONTEXT = 21
GLOBALS = re.compile(
    r"vcm: globals cr0=([0-9a-f]{8}) id0=[0-9a-f]{8} gfsr=([0-9a-f]{8}) "
    r"exid=([01]) groups=(\d+)", re.IGNORECASE
)
ROW = re.compile(
    r"vcm: smr(\d+) id=[0-9a-f]+ mask=[0-9a-f]+ cb=\d+ type=\d+ valid=[01] "
    r"raw=([0-9a-f]{8})/([0-9a-f]{8})", re.IGNORECASE
)


def read_snapshot(path):
    raw = path.read_bytes()
    encoding = "utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
    log = raw.decode(encoding)
    headers = list(GLOBALS.finditer(log))
    if not headers:
        raise ValueError("missing SMMU register header")
    header = headers[-1]
    cr0, gfsr = (int(value, 16) for value in header.groups()[:2])
    exid, groups = map(int, header.groups()[2:])
    rows = [(int(i), int(smr, 16), int(s2cr, 16))
            for i, smr, s2cr in ROW.findall(log[header.end():])]
    if not groups or [row[0] for row in rows] != list(range(groups)):
        raise ValueError(f"incomplete SMMU table ({len(rows)} of {groups} rows)")
    if bool(cr0 & 8) != bool(exid):
        raise ValueError("EXID disagrees with CR0")
    sid_bits = 0xFFFF if exid else 0x7FFF
    routes = []
    for index, smr, s2cr in rows:
        valid = (s2cr & 0x400) if exid else (smr & 0x80000000)
        if valid:
            routes.append((index, smr & sid_bits, (smr >> 16) & sid_bits,
                           s2cr & 0xFF, (s2cr >> 16) & 3))
    return routes, cr0, gfsr


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--require-profile", choices=PROFILES,
                        help="return 1 if this profile is missing a unique CB21 translation")
    args = parser.parse_args()
    try:
        routes, cr0, gfsr = read_snapshot(args.log)
    except (OSError, ValueError) as exc:
        parser.exit(2, f"Invalid snapshot: {exc}\n")
    print(f"CR0={cr0:08X} GFSR={gfsr:08X}, {len(routes)} valid SMRs")
    covered = {}
    for name, ids in PROFILES.items():
        count = 0
        print(name)
        for sid in ids:
            matches = [r for r in routes if ((sid ^ r[1]) & ~r[2]) == 0]
            count += len(matches) == 1 and matches[0][3:] == (CONTEXT, 0)
            detail = ", ".join(f"SMR{i} ({sid_value:04X}/{mask:04X}, CB{cb}, type={t})"
                               for i, sid_value, mask, cb, t in matches)
            print(f"  {sid:04X}  {detail or 'no match'}")
        print(f"  Unique CB{CONTEXT} translations: {count}/{len(ids)}")
        covered[name] = count == len(ids)
    cb_routes = sorted((sid, mask, kind) for _, sid, mask, cb, kind in routes if cb == CONTEXT)
    covered["AndroidIfe1"] &= (cb_routes == [(0x800, 0x400, 0), (0x840, 0x400, 0)]
        and (cr0 & 0x409) == 0x400 and not gfsr
        and not any(((sid ^ rule) & ~mask) == 0 for sid in PROFILES["LinuxIfe"] if sid & 1
                    for _, rule, mask, _, _ in routes))
    print("AndroidIfe1 exact routing:", covered["AndroidIfe1"])
    print("Table coverage does not establish which SID a VFE emits.")
    return int(args.require_profile is not None and
               (not covered[args.require_profile] or bool(cr0 & 1) or bool(gfsr)))


if __name__ == "__main__":
    raise SystemExit(main())
