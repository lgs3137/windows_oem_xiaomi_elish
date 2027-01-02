"""SM8250 P-state data shared by the package builder and offline checks."""
import struct
from pathlib import Path


def configure(directory: Path, ceiling: int):
    if ceiling not in (587, 670):
        raise ValueError('Unvalidated Adreno 650 frequency')
    files = sorted(directory.glob('qcdxkmbase8280*.bin'))
    assert len(files) == 3
    for f in files:
        data = bytearray(f.read_bytes())
        start = data.index(b'GRAPHICS_FREQ_CONTROL\0')
        end = data.index(b'GRAPHICS_BW_CONTROL\0', start)
        records = []
        while (start := data.find(b'PSTATE\0\0\0\x08\0', start, end)) >= 0:
            records.append(start)
            start += 11
        read = lambda offset: struct.unpack_from('<Q', data, offset)[0]
        assert len(records) in (5, 9, 10)
        assert [read(p+23) for p in records[-3:]] == [400000000, 305000000, 0]
        # Keep 5646's intermediate GMU steps, including 587 MHz on 670 builds.
        top = records[0]
        assert read(top+23) == 587000000 and read(top+75) == 256
        assert all(read(p+11) == i for i,p in enumerate(records[:-1]))
        if ceiling == 670:
            struct.pack_into('<Q', data, top+23, 670000000)
            struct.pack_into('<Q', data, top+75, 320)  # NOM_L1
        assert all(read(a+23) > read(b+23) for a,b in zip(records,records[1:]))
        f.write_bytes(data)
        print(f.name, 'MHz ceiling', ceiling, 'corner', read(records[0]+75))


if __name__ == '__main__':
    import sys
    configure(Path(sys.argv[1]), int(sys.argv[2]))
