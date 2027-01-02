"""Check bundled donor against umi 5667's instruction/configuration list.

The 5646 helper is replaced by merge_pe.py. Header sizes and restart branches
differ from the 5667 phone helper; input locks and merge checks cover them.
"""
from pathlib import Path
import runpy


def verify(directory):
    root = Path(__file__).resolve().parent
    tables = runpy.run_path(str(root / 'upstream/patcher/patch_qcdx8280_elish.py'))
    kmd_layout = {'K003', 'K004', 'K005', 'K006', 'K008', 'K009'}
    kmd_hooks = {'K125', 'K141', 'K154', 'K157', 'K165'}
    count = 0
    for file in tables['FILES']:
        if file['name'] == 'qcsmmu8250.sys':
            continue  # elish-soc patches its own locked SMMU input
        data = (directory / file['name']).read_bytes()
        for ident, offset, old, new, description in file['patches']:
            if file['name'] == 'qcdxkm8280.sys' and ident in kmd_layout | kmd_hooks:
                continue
            if not isinstance(new, str):
                continue  # embedded GMU/SQE blobs and revision covered by input lock
            expected = bytes.fromhex(new)
            if data[offset:offset + len(expected)] != expected:
                raise ValueError(f'{file["name"]} {ident} at {offset:#x}: {description}')
            count += 1
    assert (directory / 'qcdxx86compiler8280.dll').read_bytes() == (directory / 'qcdxchpecompiler8280.dll').read_bytes()
    print(f'Verified umi 5667 donor: {count} literal instruction/configuration patches and x86 compiler copy')


if __name__ == '__main__':
    import sys
    verify(Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent / 'vendor')
