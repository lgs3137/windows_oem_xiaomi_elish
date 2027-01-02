"""Create the pinned host compatibility image from the immutable vendor file."""
from pathlib import Path
import argparse
import hashlib
import json
import struct
import pefile

p = argparse.ArgumentParser()
p.add_argument('--original', type=Path, required=True)
p.add_argument('--code', type=Path, required=True)
p.add_argument('--gp-code', type=Path)
p.add_argument('--dual-fs', action='store_true')
p.add_argument('--legacy-path-code', type=Path)
p.add_argument('--legacy-fd-code', type=Path)
p.add_argument('--output', type=Path, required=True)
p.add_argument('--report', type=Path, required=True)
a = p.parse_args()
raw = a.original.read_bytes()
expected = 'e069be7deb5d0b978638e04d462ffd5ec6f93ed29a477e4cb75e78c24d293cc4'
if hashlib.sha256(raw).hexdigest() != expected:
    raise SystemExit('Unrecognized original TrEE image')
image = pefile.PE(data=raw)
code = a.code.read_bytes()
if len(code) != 0x19994 - 0x18ba4:
    raise SystemExit('Unexpected linked code length')
gp = a.gp_code.read_bytes() if a.gp_code else None
if gp is not None and len(gp) != 0xa708 - 0xa678:
    raise SystemExit('Unexpected GP device fragment length')
security = image.OPTIONAL_HEADER.DATA_DIRECTORY[4]
if security.VirtualAddress != 0x2a800 or security.VirtualAddress + security.Size != len(raw):
    raise SystemExit('Unexpected certificate layout')
result = bytearray(raw[:security.VirtualAddress])
regions = []
fragments = [(0x18ba4, 0x18bd8), (0x19928, 0x19994)]
if gp is not None:
    fragments.insert(0, (0xa678, 0xa708))
for start, end in fragments:
    offset = image.get_offset_from_rva(start)
    payload = gp if start == 0xa678 else code[start - 0x18ba4:end - 0x18ba4]
    before = bytes(result[offset:offset + len(payload)])
    result[offset:offset + len(payload)] = payload
    regions.append({'StartRVA': f'{start:08x}', 'EndRVAExclusive': f'{end:08x}',
                    'Original': before.hex(), 'Candidate': payload.hex()})
if a.dual_fs:
    # Successful native GP registration stores bit 3 at 0x147d8. Continue
    # through the native bit-1 check/legacy registration rather than exit.
    # A successful legacy registration returns to that same check and exits;
    # existing bit checks prevent duplicate registration. No new call ABI.
    start,target=0x147dc,0x146d8
    offset=image.get_offset_from_rva(start)
    before=bytes(result[offset:offset+4])
    if before!=struct.pack('<I',0x14000011):
        raise SystemExit('Unexpected native filesystem registration exit')
    payload=struct.pack('<I',0x14000000|(((target-start)//4)&0x3ffffff))
    result[offset:offset+4]=payload
    regions.append({'StartRVA':f'{start:08x}','EndRVAExclusive':f'{start+4:08x}',
                    'Original':before.hex(),'Candidate':payload.hex()})
    start=0x1474c
    offset=image.get_offset_from_rva(start)
    before=bytes(result[offset:offset+4])
    original=struct.unpack('<I',before)[0]
    if original!=0x371806a9:raise SystemExit('Unexpected native GP-already-registered branch')
    payload=struct.pack('<I',(original&~(0x3fff<<5))|((((0x146d8-start)//4)&0x3fff)<<5))
    result[offset:offset+4]=payload
    regions.append({'StartRVA':f'{start:08x}','EndRVAExclusive':f'{start+4:08x}',
                    'Original':before.hex(),'Candidate':payload.hex()})
if a.legacy_path_code:
    if not a.dual_fs:
        raise SystemExit('Legacy vendor path mapping requires both native listeners')
    path_code = a.legacy_path_code.read_bytes()
    if len(path_code) != 0x5dcc - 0x5b9c:
        raise SystemExit('Unexpected legacy path fragment length')
    for start, end in ((0x5b9c, 0x5bc4), (0x5c88, 0x5c8c), (0x5d98, 0x5dcc)):
        offset = image.get_offset_from_rva(start)
        payload = path_code[start - 0x5b9c:end - 0x5b9c]
        before = bytes(result[offset:offset + len(payload)])
        result[offset:offset + len(payload)] = payload
        regions.append({'StartRVA': f'{start:08x}', 'EndRVAExclusive': f'{end:08x}',
                        'Original': before.hex(), 'Candidate': payload.hex()})
if a.legacy_fd_code:
    if not a.legacy_path_code:
        raise SystemExit('Legacy descriptor mapping requires the unified path mapping')
    fd_code = a.legacy_fd_code.read_bytes()
    if len(fd_code) != 0x7edc - 0x59cc:
        raise SystemExit('Unexpected legacy descriptor fragment length')
    for start, end in ((0x59cc, 0x59d0), (0x59d4, 0x59d8), (0x5a78, 0x5ab0),
                       (0x7cf8, 0x7d20), (0x7ed8, 0x7edc)):
        offset = image.get_offset_from_rva(start)
        payload = fd_code[start - 0x59cc:end - 0x59cc]
        before = bytes(result[offset:offset + len(payload)])
        result[offset:offset + len(payload)] = payload
        regions.append({'StartRVA': f'{start:08x}', 'EndRVAExclusive': f'{end:08x}',
                        'Original': before.hex(), 'Candidate': payload.hex()})
struct.pack_into('<II', result, security.get_file_offset(), 0, 0)
checksum_offset = image.OPTIONAL_HEADER.get_field_absolute_offset('CheckSum')
struct.pack_into('<I', result, checksum_offset, 0)
patched = pefile.PE(data=result)
struct.pack_into('<I', result, checksum_offset, patched.generate_checksum())
patched = pefile.PE(data=result)
if patched.OPTIONAL_HEADER.SizeOfImage != image.OPTIONAL_HEADER.SizeOfImage:
    raise SystemExit('Image layout changed')
for old, new in zip(image.sections, patched.sections):
    if old.Name != new.Name or old.VirtualAddress != new.VirtualAddress:
        raise SystemExit('Section layout changed')
    if old.Name.rstrip(bytes([0])) != b'.text' and old.get_data() != new.get_data():
        raise SystemExit('Non-code section changed')
a.output.write_bytes(result)
a.report.write_text(json.dumps({'OriginalSHA256': expected,
    'UnsignedCandidateSHA256': hashlib.sha256(result).hexdigest(),
    'Regions': regions,
    'Semantics': 'Only the exact built-in TPM name and FFFFFFFF/0/0 lookup reply become NOT_FOUND; only NOT_FOUND with TPM app ID zero is optional' + ('; GP callback preserves the actual device handle from driver context +0x118 in its unused stack slot +0x48, calls the unchanged native initializer, and marks ready only on success' if gp is not None else '') + ('; register both unchanged native filesystem handlers through their existing registration-bit checks' if a.dual_fs else '') + ('; legacy /data/vendor/ paths match native GP mapping after original input-length validation' if a.legacy_path_code else '') + ('; expose nonnegative legacy descriptors, restore the kernel-handle sign bit for native FD operations, preserve native open failures' if a.legacy_fd_code else ''),
    'UnwindAndImageLayoutUnchanged': True,
    'DiagnosticDifference': 'Lookup success/error WPP block and first-TPM-error WPP block replaced; caller connection errors still propagate' + ('; GP callback entry/not-ready WPP blocks replaced; native initializer and file errors remain observable' if gp is not None else '') + ('; legacy path entry/last-append-error WPP replaced, append failures return unchanged' if a.legacy_path_code else '') + ('; unsupported-command error WPP and file-open entry WPP replaced; native error returns preserved' if a.legacy_fd_code else ''),
    'Signing': 'Original certificate removed; candidate must be signed with the project certificate',
    'Services': ['PassThrough', 'MemSharing'],
    'DualNativeFileListeners': a.dual_fs,
    'LegacyVendorPathMapping': bool(a.legacy_path_code),
    'LegacyPositiveFileDescriptors': bool(a.legacy_fd_code),
    'Unchanged': ['TA images', 'TA authentication', 'SCM marshalling', 'RPMB callback', 'RPMB commands', 'boot metadata']
}, indent=2) + chr(10), encoding='utf-8')
