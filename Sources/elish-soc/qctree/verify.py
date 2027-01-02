"""Check the quarantined reference without producing a driver package."""
from pathlib import Path
import hashlib
import json

import pefile


def main():
    here = Path(__file__).resolve().parent
    reference = json.loads((here / 'reference.json').read_text(encoding='utf-8'))
    vendor = here / 'vendor'
    if {p.name for p in vendor.iterdir()} != set(reference['files']):
        raise SystemExit('Unexpected reference files')
    for name, expected in reference['files'].items():
        if hashlib.sha256((vendor / name).read_bytes()).hexdigest() != expected:
            raise SystemExit(f'Unexpected hash for {name}')
    with pefile.PE(str(vendor / 'QcTrEE8250.sys')) as image:
        sections = [[s.Name.hex(), s.VirtualAddress, hashlib.sha256(s.get_data()).hexdigest()]
                    for s in image.sections]
    if sections != reference['sections']:
        raise SystemExit('Reference PE sections changed')
    platform = here.parents[2] / 'Platform'
    for inf in platform.rglob('*.inf'):
        data = inf.read_bytes()
        text = data.decode('utf-16' if data.startswith(b'\xff\xfe') else 'latin1')
        if ('qcom2576' in text.lower() or 'dev_2576' in text.lower()) and inf != platform / 'QCDX/TrEE/ElishTree8250.inf':
            raise SystemExit(f'Unexpected QCOM2576 package in {inf}')
    print('Verified reference files and QCOM2576 package isolation')


if __name__ == '__main__':
    main()
