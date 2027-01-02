"""Replace the bundled 5646 display/power/bridge sections with elish builds.
The original patched Qualcomm sections and hook slots stay at their existing RVAs.
"""
import hashlib, os
if not __debug__: raise RuntimeError('This build requires Python assertions')
import sys, struct, pefile
A, B = (bytearray(open(x, 'rb').read()) for x in sys.argv[1:3]); pa, pb = pefile.PE(data=bytes(A)), pefile.PE(data=bytes(B)); D = pefile.DIRECTORY_ENTRY
u32 = lambda d, o: struct.unpack_from('<I', d, o)[0]; up = lambda v, a: (v + a - 1) & ~(a - 1)
if hashlib.sha256(A).hexdigest() != 'a031440a7e83b90741374a46e1968c79da8f788b0e356b405c62ef3d03a2d01a':
    raise ValueError('Expected the exact donor QCDX 5646 package')
assert pa.FILE_HEADER.Machine == pb.FILE_HEADER.Machine == 0xaa64
assert all(not s.Characteristics & 0x20000000 for s in pb.sections[1:])
assert [s.Name.rstrip(b'\0') for s in pa.sections[-2:]] == [b'.umi',b'.umid']
END = pa.sections[-2].VirtualAddress
assert END == 0x3f3000 and pa.OPTIONAL_HEADER.AddressOfEntryPoint == END + 0xc0
assert len(pa.DIRECTORY_ENTRY_IMPORT)==6 and all(d.struct.FirstThunk<END for d in pa.DIRECTORY_ENTRY_IMPORT[:4])
assert all(d.struct.FirstThunk>=END for d in pa.DIRECTORY_ENTRY_IMPORT[4:])
# The v4 dump showed VedStartEngine calling VedSmmuSetState before a
# context existed. Preserve the failed NTSTATUS and the common cleanup.
# A leaf branch in PAGE padding tests the context before the virtual call.
page=next(x for x in pa.sections if x.Name.rstrip(bytes(1))==b'PAGE')
assert page.VirtualAddress+page.Misc_VirtualSize==0x3ec188
tail=page.PointerToRawData+page.Misc_VirtualSize
assert A[tail:tail+16]==bytes(16) and page.Misc_VirtualSize+16<=page.SizeOfRawData
struct.pack_into('<I',A,page.get_file_offset()+8,page.Misc_VirtualSize+16)
def branch(pc,dest): return 0x14000000 | (((dest-pc)//4)&0x3ffffff)
pc=0x37ca18; off=pa.get_offset_from_rva(pc)
assert u32(A,off)==0xf97abea8 and u32(A,pa.get_offset_from_rva(0x3a1854))==0xf97ccc15
struct.pack_into('<4I',A,tail,0xf97ccea8,0xb4000008|((((0x37ca3c-0x3ec18c)//4)&0x7ffff)<<5),u32(A,off),branch(0x3ec194,pc+4))
struct.pack_into('<I',A,off,branch(pc,0x3ec188))
T = pb.sections[0]; assert T.Name.startswith(b'.text') and T.VirtualAddress == 0x1000
DL = END - 0x1000; img = bytearray(pb.get_memory_mapped_image()); size = up(pb.OPTIONAL_HEADER.SizeOfImage, 0x1000); img += bytes(size - len(img)); assert pb.OPTIONAL_HEADER.SectionAlignment == 0x1000
tend = up(T.VirtualAddress + T.Misc_VirtualSize, 0x1000); dirA, dirB = pa.OPTIONAL_HEADER.DATA_DIRECTORY, pb.OPTIONAL_HEADER.DATA_DIRECTORY
mapped = lambda pe: bytes(pe.get_memory_mapped_image()); ma = mapped(pa)
# 1. addresses stored in the helper's data (relocations): move them, and collect them for the new table
base, relB = pa.OPTIONAL_HEADER.ImageBase - pb.OPTIONAL_HEADER.ImageBase, []
for blk in getattr(pb, 'DIRECTORY_ENTRY_BASERELOC', []):
    for e in blk.entries:
        if e.type == 0: continue
        assert e.type == 10, e.type; v = struct.unpack_from('<Q', img, e.rva)[0]; struct.pack_into('<Q', img, e.rva, v + base + DL); relB.append(e.rva + DL)
# 2. imports: descriptor, name table and address table entries hold RVAs
ib = b''
for d in pb.DIRECTORY_ENTRY_IMPORT:
    s = d.struct
    for tab in {s.OriginalFirstThunk, s.FirstThunk}:
        k = tab
        while (v := struct.unpack_from('<Q', img, k)[0]):
            if not v >> 63: struct.pack_into('<Q', img, k, v + DL)
            k += 8
    ib += struct.pack('<5I', s.OriginalFirstThunk + DL, 0, 0, s.Name + DL, s.FirstThunk + DL)
ia = b''.join(struct.pack('<5I', d.struct.OriginalFirstThunk, d.struct.TimeDateStamp, d.struct.ForwarderChain, d.struct.Name, d.struct.FirstThunk) for d in pa.DIRECTORY_ENTRY_IMPORT[:4])
# 3. exception table: 8 bytes each on ARM64 (function, packed data or RVA of unwind data)
xa = ma[dirA[3].VirtualAddress:][:dirA[3].Size]
xa = b''.join(struct.pack('<II',f,w) for f,w in struct.iter_unpack('<II',xa) if f < END)
assert xa == pa.get_data(pa.sections[4].VirtualAddress,len(xa))
xb = b''
for o in range(dirB[3].VirtualAddress, dirB[3].VirtualAddress + dirB[3].Size, 8):
    f, w = struct.unpack_from('<2I', img, o)
    if not f: continue
    if not w & 3:   # unwind data may name a handler: none expected in this code
        assert not u32(img, w) >> 20 & 1, 'exception handler in helper'; w += DL
    xb += struct.pack('<2I', f + DL, w)
# 4. relocations
ra = ma[dirA[5].VirtualAddress:][:dirA[5].Size]
ra = ra[:sum(b.struct.SizeOfBlock for b in pa.DIRECTORY_ENTRY_BASERELOC if b.struct.VirtualAddress < END)]
assert ra == pa.get_data(pa.sections[-3].VirtualAddress,len(ra))
rb = b''
for pg in sorted({r & ~0xFFF for r in relB}):
    e = [0xA000 | (r & 0xFFF) for r in sorted(relB) if r & ~0xFFF == pg]; e += [0] * (len(e) & 1); rb += struct.pack('<2I', pg, 8 + 2 * len(e)) + struct.pack(f'<{len(e)}H', *e)
# 5. where the helper wants to know itself
exp = pb.DIRECTORY_ENTRY_EXPORT.symbols if hasattr(pb, 'DIRECTORY_ENTRY_EXPORT') else []; ENTRY = pb.OPTIONAL_HEADER.AddressOfEntryPoint; m = img.find(struct.pack('<Q', 0x4547524D494D55)); assert m > 0 and img.find(struct.pack('<Q', 0x4547524D494D55), m + 1) < 0
donor = pa.get_offset_from_rva(0x40d028)
magic,self_rva,original = struct.unpack_from('<QII',A,donor)
assert magic == 0x4547524D494D55 and self_rva == pa.OPTIONAL_HEADER.AddressOfEntryPoint == 0x3f30c0
assert original == 0x167280
struct.pack_into('<2I', img, m + 8, ENTRY + DL, original)
data = bytearray(img[tend:size]); tab = {}
for k, v in (('imp', ia + ib + bytes(20)), ('exc', xa + xb), ('rel', ra + rb)): data += bytes(-len(data) % 16); tab[k] = (tend + DL + len(data), len(v)); data += v
code = img[0x1000:tend]
# The upstream 5646 donor already branches into its .umi section. Relink
# all five restart stages and the one-time ZAP call before discarding it.
from restart_sites import SITES, bl
exports = {e.name: e.address + DL for e in exp}
for name, (pc, old) in SITES.items():
    off = pa.get_offset_from_rva(pc)
    assert u32(A, off) == bl(pc, old), name
    assert END <= exports[name] < END + len(code)
    struct.pack_into('<I', A, off, bl(pc, exports[name]))
# Reuse the two vendor helper section headers and discard their entire raw payload.
n = pa.FILE_HEADER.NumberOfSections - 2
hd = pa.sections[-2].get_file_offset()
oh = pa.OPTIONAL_HEADER.get_file_offset()
A = A[:pa.sections[-2].PointerToRawData]
assert len(A) % 512 == 0
struct.pack_into('<I', A, oh + 16, ENTRY + DL)
for nm, va, raw, ch in ((b'.elish', END, code, 0x68000020), (b'.eldata', tend + DL, data, 0xC8000040)):
    vs = len(raw); raw = bytes(raw) + bytes(-len(raw) % 512); A[hd:hd + 40] = struct.pack('<8s6I2HI', nm, vs, va, len(raw), len(A), 0, 0, 0, 0, ch); A += raw; hd += 40
struct.pack_into('<H', A, pa.FILE_HEADER.get_file_offset() + 2, n + 2); struct.pack_into('<I', A, oh + 56, up(tend + DL + len(data), 0x1000))
for i, v in ((1, tab['imp']), (3, tab['exc']), (4, (0, 0)), (5, tab['rel'])): struct.pack_into('<2I', A, oh + 112 + 8 * i, *v)
# dxgkrnl validates the numerical file version against the display INF at AddDevice.
version=tuple(map(int,os.environ['ELISH_DRIVER_VERSION'].split('.')))
assert len(version)==4 and all(0<=x<65535 for x in version)
v=pa.VS_FIXEDFILEINFO[0]
assert (v.FileVersionMS,v.FileVersionLS)==(0x1e0000,0x1117160e)
struct.pack_into('<II',A,v.get_file_offset()+8,version[0]<<16|version[1],version[2]<<16|version[3])
struct.pack_into('<I', A, oh + 64, 0); pe = pefile.PE(data=bytes(A)); struct.pack_into('<I', A, oh + 64, pe.generate_checksum()); pe = pefile.PE(data=bytes(A))
assert pe.verify_checksum() and pe.OPTIONAL_HEADER.AddressOfEntryPoint == ENTRY+DL
assert pe.get_dword_at_rva(m+DL+8) == ENTRY+DL and pe.get_dword_at_rva(m+DL+12)==original
imports=lambda p,n=None: [(d.dll,i.name,i.ordinal) for d in p.DIRECTORY_ENTRY_IMPORT[:n] for i in d.imports]
assert imports(pe)==imports(pa,4)+imports(pb)
entries=[v[0] for v in struct.iter_unpack('<II',xa+xb)]
assert entries == sorted(entries) and len(entries)==len(set(entries))
assert all(x.PointerToRawData==pe.get_offset_from_rva(x.AddressOfRawData) for x in [d.struct for d in pe.DIRECTORY_ENTRY_DEBUG])
assert all(not (s.Characteristics & 0x20000000 and s.Characteristics & 0x80000000) for s in pe.sections[-2:])
open(sys.argv[3], 'wb').write(A)
print(f'[+] helper code merged at {END:x}, entry {ENTRY + DL:x} -> Qualcomm {original:x}, {len(relB)} addresses, {len(xb) // 8} functions')
