"""check_merged.py <original.sys> <helper.sys> <merged.sys>: loads all three like Windows would (at a high random address) and compares; then runs the merged entry point in an emulator with fake kernel functions."""

import os, sys, struct, pefile

o, h, m = (pefile.PE(x) for x in sys.argv[1:4])
BASE = 0xFFFFF80012340000


def load(pe, base):
    i = bytearray(pe.get_memory_mapped_image())
    i += bytes(pe.OPTIONAL_HEADER.SizeOfImage - len(i))
    d = base - pe.OPTIONAL_HEADER.ImageBase
    for b in pe.DIRECTORY_ENTRY_BASERELOC:
        for e in b.entries:
            if e.type == 10:
                struct.pack_into('<Q', i, e.rva, struct.unpack_from('<Q', i, e.rva)[0] + d & 2**64 - 1)
            else:
                assert e.type == 0, e.type
    return i


mi = load(m, BASE)
oi = load(o, BASE)
END = m.sections[-2].VirtualAddress
DL = END - 0x1000
hi = load(h, BASE + DL)
assert mi[0x312840:0x312844]==oi[0x312840:0x312844]==struct.pack("<I",0x14000097)
assert mi[0xb2f8:0xb314]==oi[0xb2f8:0xb314]
assert struct.unpack_from('<I',mi,0x37ca18)==(0x1401bddc,)
assert struct.unpack_from('<4I',mi,0x3ec188)==(0xf97ccea8,0xb4c84588,0xf97abea8,0x17fe4222)
oi[0x37ca18:0x37ca1c]=mi[0x37ca18:0x37ca1c]
oi[0x3ec188:0x3ec198]=mi[0x3ec188:0x3ec198]
v=m.VS_FIXEDFILEINFO[0]
version=tuple(map(int,os.environ['ELISH_DRIVER_VERSION'].split('.')))
assert (v.FileVersionMS>>16,v.FileVersionMS&65535,v.FileVersionLS>>16,v.FileVersionLS&65535)==version
off=m.get_rva_from_offset(v.get_file_offset()+8)
oi[off:off+8]=mi[off:off+8]
from restart_sites import SITES
exports = {e.name: e.address + DL for e in h.DIRECTORY_ENTRY_EXPORT.symbols}
for name, (pc, old) in SITES.items():
    for image, target in ((oi, old), (mi, exports[name])):
        op = struct.unpack_from('<I', image, pc)[0]
        assert op >> 26 == 0x25 and pc + ((op & 0x3ffffff) << 2) == target
    oi[pc:pc+4] = mi[pc:pc+4]
diff = [k for k in range(0x1000, END) if oi[k] != mi[k]]
print('Qualcomm part, bytes that differ:', len(diff))
iat = set()
for d in h.DIRECTORY_ENTRY_IMPORT:
    for tab in (d.struct.OriginalFirstThunk, d.struct.FirstThunk):
        for k in range(len(d.imports) + 1):
            iat |= set(range(tab + 8 * k, tab + 8 * k + 8))
bad = [k for k in range(0x1000, h.OPTIONAL_HEADER.SizeOfImage) if hi[k] != mi[k + DL] and k not in iat]
pd = h.OPTIONAL_HEADER.DATA_DIRECTORY[3]
print(
    'helper part, bytes that differ (own address + Qualcomm entry):',
    len([k for k in bad if not pd.VirtualAddress <= k < pd.VirtualAddress + pd.Size]),
)
names = lambda pe: [(d.dll.decode().lower(), i.name.decode()) for d in pe.DIRECTORY_ENTRY_IMPORT for i in d.imports]
core = sum(len(d.imports) for d in o.DIRECTORY_ENTRY_IMPORT[:4])
assert not diff and names(m) == names(o)[:core] + names(h)
magic = hi.index(struct.pack('<Q',0x4547524D494D55))
assert all(magic+8 <= k < magic+16 for k in bad),bad[:16]
assert struct.unpack_from('<II',mi,magic+DL+8) == (m.OPTIONAL_HEADER.AddressOfEntryPoint,0x167280)
assert m.verify_checksum()
if '--emulate' not in sys.argv: sys.exit(0)
x = m.OPTIONAL_HEADER.DATA_DIRECTORY[3]
f = [struct.unpack_from('<I', mi, x.VirtualAddress + k)[0] for k in range(0, x.Size, 8)]
print('exception table sorted:', f == sorted(f), len(f))
s = m.sections
print(
    'sections follow each other:',
    all((a.VirtualAddress + a.Misc_VirtualSize + 0xFFF & ~0xFFF) == b.VirtualAddress for a, b in zip(s, s[1:])),
    'checksum',
    m.verify_checksum(),
)
from unicorn import *
from unicorn.arm64_const import *

B2 = 0x140000000
mi = load(m, B2)
mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
mu.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
mu.mem_map(B2, len(mi) + 0xFFFF & ~0xFFFF)
ST = 0x70000000
HP = 0x80000000
FN = 0x90000000
mu.mem_map(ST, 0x100000)
mu.mem_map(HP, 0x4000000)
mu.mem_map(FN, 0x100000)
mu.mem_write(FN, b'\xc0\x03\x5f\xd6' * 0x40000)
fn = {}
k = 0
for d in m.DIRECTORY_ENTRY_IMPORT:
    for q, i in enumerate(d.imports):
        a = FN + 16 * k
        k += 1
        fn[a] = i.name.decode()
        struct.pack_into('<Q', mi, d.struct.FirstThunk + 8 * q, a)
mu.mem_write(B2, bytes(mi))
hp = [HP + 0x1000]
log = []
END_ = FN + 0xFFFF0
R = [UC_ARM64_REG_X0 + j for j in range(8)]
depth = []
QE = B2 + 0x167280
unk = {}


def s8(a):
    try:
        return bytes(mu.mem_read(a, 200)).split(b'\0')[0].decode('latin1')
    except UcError:
        return '?'


def alloc(n):
    p = hp[0]
    hp[0] += n + 0xFFFF & ~0xFFFF
    assert hp[0] < HP + 0x4000000
    return p


def code(uc, a, n, u):
    if a == QE:
        log.append('*** Qualcomm entry point: driver object %x' % mu.reg_read(R[0]))
        mu.reg_write(R[0], 0)
        mu.reg_write(UC_ARM64_REG_PC, mu.reg_read(UC_ARM64_REG_LR))
        return
    if a not in fn:
        return
    g = fn[a]
    x = [mu.reg_read(r) for r in R]
    ret = 0
    if g in ('ExAllocatePool2', 'ExAllocatePoolWithTag'):
        ret = alloc(x[1])
    elif g in ('MmMapIoSpaceEx', 'MmMapIoSpace'):
        ret = alloc(min(x[1], 0x100000))
        log.append('map %x' % x[0])
    elif g == 'KeQueryPerformanceCounter':
        if x[0]:
            mu.mem_write(x[0], struct.pack('<Q', 19200000))
        ret = 1000000
    elif g == 'IoCreateDriver':
        dob = alloc(0x200)
        log.append('IoCreateDriver')
        mu.reg_write(R[0], dob)
        mu.reg_write(R[1], 0)
        mu.reg_write(UC_ARM64_REG_PC, x[1])
        return
    elif g == 'ZwOpenKey':
        mu.mem_write(x[0],struct.pack('<Q',0x44))
    elif g == 'ZwQueryValueKey' and x[4] < 128:
        ret = 0xc0000034
    elif g=='ZwSetValueKey':
        assert x[3]==4 and x[5]==4
        log.append('guard updated')
    elif g=='ZwFlushKey': log.append('flushed')
    elif g == 'ZwCreateFile':
        ret = 0xC0000034
        log.append('open file (refused in this test)')
    elif g == 'PsCreateSystemThread':
        log.append('thread at %x' % (x[5] - B2))
        mu.mem_write(x[0], struct.pack('<Q', 0x44))
    elif g == 'IoCreateDevice':
        mu.mem_write(x[6], struct.pack('<Q', alloc(0x200)))
        log.append('IoCreateDevice')
    elif g == 'RtlInitUnicodeString':
        n=0
        while x[1] and mu.mem_read(x[1]+n,2)!=bytes(2): n+=2
        mu.mem_write(x[0], struct.pack('<HHIQ', n, n+2, 0, x[1]))
    elif g in ('memset', 'memcpy'):
        (
            mu.mem_write(x[0], bytes([x[1] & 255]) * x[2])
            if g == 'memset'
            else mu.mem_write(x[0], bytes(mu.mem_read(x[1], x[2])))
        )
        ret = x[0]
    else:
        unk[g] = unk.get(g, 0) + 1
    mu.reg_write(R[0], ret)
    mu.reg_write(UC_ARM64_REG_PC, mu.reg_read(UC_ARM64_REG_LR))


mu.hook_add(UC_HOOK_CODE, code)
drv, reg = HP + 0x100, HP + 0x800
mu.mem_write(drv + 0x68, struct.pack('<Q', 0x1234))
mu.reg_write(UC_ARM64_REG_SP, ST + 0xF0000)
mu.reg_write(R[0], drv)
mu.reg_write(R[1], reg)
mu.reg_write(UC_ARM64_REG_LR, END_)
try:
    mu.emu_start(B2 + m.OPTIONAL_HEADER.AddressOfEntryPoint, END_, count=400000000)
    print('entry point returned %x' % mu.reg_read(R[0]))
except UcError as e:
    print('STOPPED', e, 'pc rva %x' % (mu.reg_read(UC_ARM64_REG_PC) - B2))
print('\n'.join('  ' + l for l in log))
print('unload routine cleared:', struct.unpack('<Q', mu.mem_read(drv + 0x68, 8))[0] == 0)
print('slots', [hex(v - B2) if v else 0 for v in struct.unpack('<4Q', mu.mem_read(B2 + 0x2E7E00, 32))])
print('other calls', unk)

assert mu.reg_read(UC_ARM64_REG_PC)==END_ and mu.reg_read(R[0])==0
assert any('*** Qualcomm entry point' in msg for msg in log)
assert END <= struct.unpack('<Q',mu.mem_read(B2+0x2e7e00,8))[0]-B2 < m.sections[-1].VirtualAddress
assert all(END <= slot-B2 < m.sections[-1].VirtualAddress for slot in struct.unpack('<4Q',mu.mem_read(B2+0x2e7e00,32)))
assert log[:2]==['guard updated','flushed']
