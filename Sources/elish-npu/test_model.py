"""A minimal ONNX IR 7 model for the elish custom WinML operator."""
from pathlib import Path
import sys


def var(n):
    return bytes([n]) if n < 128 else bytes([128 | (n & 127)]) + var(n >> 7)


def field(i, v):
    if isinstance(v, int):
        return var(i * 8) + var(v)
    if isinstance(v, str):
        v = v.encode('ascii')
    return var(i * 8 + 2) + var(len(v)) + v


def tensor(name, rows, cols, dtype):
    shape = field(1, field(1, rows)) + field(1, field(1, cols))
    return field(1, name) + field(2, field(1, field(1, dtype) + field(2, shape)))


domain = 'com.xiaomi.elish'
node = field(1, 'A') + field(1, 'B') + field(2, 'C') + field(4, 'HvxMatMul') + field(7, domain)
graph = field(1, node) + field(2, 'elish-hvx')
graph += field(11, tensor('A', 64, 256, 2)) + field(11, tensor('B', 256, 128, 2))
graph += field(12, tensor('C', 64, 128, 6))
model = field(1, 7) + field(7, graph) + field(8, field(2, 12)) + field(8, field(1, domain) + field(2, 1))
Path(sys.argv[1]).write_bytes(model)
