"""Prepare the alternate SM8250 package tree in an empty build directory."""
from pathlib import Path
import os, json, pefile
import subprocess, shutil, sys, struct, hashlib
if not __debug__: raise RuntimeError('Python assertions required')
here=Path(__file__).resolve().parent
root=here.parents[1]; q=root/'Sources/elish-qcdx'; n=root/'Sources/elish-npu'
sources=here.parent
locked=json.loads((here/'inputs.json').read_text(encoding='utf-8'))
for name,digest in locked['vendor_sha256'].items():
    assert hashlib.file_digest((sources/name).open('rb'), 'sha256').hexdigest()==digest, name
vendor=q/'vendor'
sys.path.insert(0,str(q))
from verify_vendor import verify as verify_gpu_vendor
verify_gpu_vendor(vendor)
firmware={'a650_zap':q/'firmware','venus':q/'firmware/venus','cdsp':n/'firmware'}
b=Path(sys.argv[1]).resolve(); out=b/'packages'; diagnostics=b/'diagnostics'; diagnostics.mkdir(parents=True); out.mkdir(parents=True,exist_ok=any(x in sys.argv for x in ['--npu-only','--power-only','--display-only']))
sb,nb=(Path(p).resolve() for p in sys.argv[2:4])
def use_temp(work):
    for key in ('TEMP','TMP','TMPDIR'): os.environ[key]=str(work)
def run(*args): subprocess.run(args,check=True)
def py(*args): run(sys.executable,'-X','utf8',*args)
def cp(src,dst,patterns):
    dst.mkdir(parents=True,exist_ok=True)
    for pat in patterns:
        found=list(src.glob(pat)); assert found, (src,pat)
        for f in found: shutil.copyfile(f,dst/f.name)
def edit(folder,changes):
    path,=folder.glob('*.inf'); data=path.read_bytes()
    enc='utf-16' if data.startswith(b'\xff\xfe') else 'latin1'
    text=data.decode(enc)
    for old,new in changes:
        assert old in text,old
        text=text.replace(old,new)
    path.write_bytes(text.encode(enc))
def verify_split(path):
    data=path.read_bytes(); assert data[:6]==b'\x7fELF\x01\x01'
    phoff,=struct.unpack_from('<I',data,28); size,count=struct.unpack_from('<HH',data,42)
    assert phoff==52 and size==32 and 0<count<=100 and len(data)>=phoff+size*count
    lo,hi=2**32,0
    for i in range(count):
        typ,off,va,pa,fs,ms,fl,al=struct.unpack_from('<8I',data,phoff+i*size)
        if fs: assert path.with_suffix(f'.b{i:02}').stat().st_size==fs
        if typ==1 and (fl>>24)&7!=2 and ms:
            assert fs<=ms
            lo=min(lo,pa); hi=max(hi,pa+ms)
    assert 0<hi-lo<={'cdsp':0x1400000,'venus':0x500000,'a650_zap':0x2000}[path.stem]
    print(path.name,'payload span',hex(hi-lo))
for part in ('a650_zap','venus','cdsp'): verify_split(firmware[part]/(part+'.mdt'))
def package_npu():
    use_temp(nb)
    py(q/'compile.py',nb/'obj','--npu-only')
    run(n/'build_ml.cmd',nb/'obj')
    run('aarch64-w64-mingw32-clang','-O2',n/'npu.c','-o',nb/'obj/npu.exe')
    run('aarch64-w64-mingw32-clang','-O2','-I',n,n/'nn-check.c','-o',nb/'obj/nn-check.exe')
    cp(nb/'obj',diagnostics/'elish-npu',['npu.exe','nn-check.exe','winml_test.exe','directml_probe.exe','hvx.onnx'])
    # TFLite is an optional diagnostic, with a separate, explicit dependency build.
    optional=n/'tools/bin/npubench.exe'; stamp=n/'tools/bin/npubench-build.json'
    if optional.exists() or stamp.exists():
        meta=json.loads(stamp.read_text())
        current={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in (n/'tflite').iterdir()
                 if p.suffix in ('.c','.cc','.h') or p.name=='CMakeLists.txt'}
        assert current==meta['Sources'], 'Rebuild optional TFLite diagnostic with tflite/build.py'
        with pefile.PE(str(optional),fast_load=True) as pe:
            assert pe.FILE_HEADER.Machine==0xaa64, 'TFLite diagnostic must be ARM64'
            assert {s.Name.hex():hashlib.sha256(s.get_data()).hexdigest() for s in pe.sections}==meta['Sections']
        cp(n/'tools/bin',diagnostics/'elish-npu',['npubench.exe','npubench-build.json'])
    cp(nb/'obj',out/'NPU',['elish-npu.sys']); cp(n,out/'NPU',['elish-npu.inf'])
    cdsp=out/'NPU/firmware'; cp(firmware['cdsp'],cdsp,['cdsp.*'])
    cp(n/'skel',cdsp,['libelish_npu_skel.so']);cp(firmware['cdsp'],cdsp,['elish_fastrpc_shell_unsigned_3'])
    cp(firmware['cdsp'],cdsp,['libhexagon_nn_skel.so'])
    assert hashlib.sha256((cdsp/'elish_fastrpc_shell_unsigned_3').read_bytes()).hexdigest()=='81b9862a82bbe333b58a2c35c815a84aaa0886017f6cba239394639cb4b79020'
def package_pep():
    cp(here/'qcpep',out/'qcpep',['qcpep.inf'])
    use_temp(sb)
    pep=sb/'pep'; shutil.copytree(here/'qcpep/QualcommPEP',pep,ignore=shutil.ignore_patterns('ARM64','build','.git'))
    # Only the local ARM64 target. Never install or re-sign third-party inputs in place.
    run('msbuild',pep/'qcpep8250/QcPep8250.vcxproj','/m','/verbosity:quiet','/p:Configuration=Release','/p:Platform=ARM64','/p:EnableInf2cat=false','/p:SignMode=Off')
    cp(pep/'ARM64/Release',out/'qcpep',['qcpep.sys'])
    tools=diagnostics/'elish-soc'
    tools.mkdir(parents=True,exist_ok=True)
    run('aarch64-w64-mingw32-clang','-O2',here/'temperature.c','-o',tools/'temperature.exe','-ldxgi','-ldxguid')
if '--power-only' in sys.argv:
    package_pep()
    sys.exit(0)
if '--npu-only' in sys.argv:
    package_npu()
    sys.exit(0)
if '--display-only' in sys.argv:
    py(q/'compile.py',b/'obj','--display-only')
    gpu=out/'GPU'
    cp(q,gpu,['qcdx8280.inf'])
    py(q/'merge_pe.py',vendor/'qcdxkm8280.sys',b/'obj/display.sys',gpu/'qcdxkm8280.sys')
    py(q/'check_merged.py',vendor/'qcdxkm8280.sys',b/'obj/display.sys',gpu/'qcdxkm8280.sys')
    cp(b/'obj',diagnostics/'elish-qcdx',['frequency.exe','encode.exe','readback*.exe','d12-*.exe','display-state.exe','present-check.exe','fps-check.exe'])
    sys.exit(0)
py(q/'compile.py',b/'obj','--display-only')
use_temp(sb)
for name in ('qcgpio','qci2c','qcsyscache'):
    dest=out/name; cp(here/name,dest,['*.inf']); cp(here/name/'vendor',dest,['*.sys'])
    if name=='qci2c':
        run(shutil.which('clang-23') or 'clang','--target=aarch64-linux-gnu','-c',here/'qci2c_stop.S','-o',sb/'stop.o')
        run('llvm-objcopy','--only-section=.text','-O','binary',sb/'stop.o',sb/'stop.bin')
        (sb/'qci2c_stop.bin').write_bytes((sb/'stop.bin').read_bytes()[0xA9E0:0xAAC4])
        shutil.copyfile(here/'patch_qci2c.py',sb/'patch_qci2c.py')
    py((sb if name=='qci2c' else here)/('patch_'+name+'.py'),dest)
for suffix in ('main','gpu'):
    node=here/'qcsmmu'/suffix; common=here/'qcsmmu/vendor'; dest=out/('qcsmmu-'+suffix)
    cp(node,dest,['*.inf']); cp(node/'vendor',dest,['SMMC.bin']); cp(common,dest,['qcsmmurs38250.sys'])
    py(here/'qcsmmu/patch_qcsmmu.py',common/'qcsmmu8250.sys',dest/'qcsmmu8250.sys')
cp(here/'qcpil/vendor',out/'qcpil',['qcpil8250.sys']); cp(here/'qcpil',out/'qcpil',['qcpil_elish.inf'])
package_pep()
use_temp(b)
gpu=out/'GPU'; cp(q,gpu,['qcdx8280.inf']); cp(vendor,gpu,['*.dll','*.so','qcdxkm*.bin'])
# The signed donor contains the 32-bit patches. Verify the final instruction
# bytes directly so a stock or partially patched DLL cannot enter the package.
import runpy
wow=runpy.run_path(str(q/'upstream/build/wow32_650.py'))['FILES']
for name,table in wow.items():
    with pefile.PE(str(gpu/name),fast_load=True) as pe:
        for rva,old,new,comment in table:
            expected=bytes.fromhex(new)
            assert pe.get_data(rva,len(expected))==expected,(name,hex(rva),comment)
assert (gpu/'qcdxx86compiler8280.dll').read_bytes()==(gpu/'qcdxchpecompiler8280.dll').read_bytes()
print('Verified WOW patches:',sum(map(len,wow.values())))
# All six 5646 encoder DLLs share source with the integrated HFI bridge.
import uuid
inf=gpu/'qcdx8280.inf'
text=inf.read_bytes().decode('utf-16')
encoders=('7790ee16-08e3-426d-aada-f96774308ea1','5aaffe75-4ea4-424c-89e3-4a1e3f9a570d')
for suffix,arch,machine,starts in [('', 'aarch64',0xaa64,[(0x368a8,0xa0fd0),(0x368d8,0xa0ff0)]),
        ('-x86','i686',0x14c,[(0x2b9b0,),(0x2ba10,)]),('-arm32','thumbv7',0x1c4,[(0x28ca4,),(0x28cec,)])]:
    obj=b/('mftcopy'+suffix+'.obj')
    run(shutil.which('clang-23') or 'clang','--target='+arch+'-pc-windows-msvc','-c',q/'upstream/vidbridge'/('mftcopy'+suffix+'.s'),'-o',obj)
    data=obj.read_bytes(); assert struct.unpack_from('<H',data)[0]==machine
    code,=[(size,ptr,nr) for name,_,_,size,ptr,_,_,nr,_,_ in struct.iter_unpack('<8sIIIIIIHHI',data[20:20+40*struct.unpack_from('<H',data,2)[0]]) if name.rstrip(b'\0')==b'.text']
    size,ptr,nr=code; assert size and not nr and len(data)>=ptr+size
    for codec,entries in zip(('h264','hevc'),starts):
        dll=gpu/('qcvidenc'+{'aarch64':'arm64x','i686':'x86','thumbv7':''}[arch]+'mft'+codec+'8280.dll')
        with pefile.PE(str(dll)) as pe:
            assert pe.FILE_HEADER.Machine==machine
            for rva in entries:
                assert pe.get_data(rva,size)==data[ptr:ptr+size],dll
                assert not any(rva-7<=e.rva<rva+size and e.type for blk in pe.DIRECTORY_ENTRY_BASERELOC for e in blk.entries)
        # Verify both the original and the renamed GUIDs. A missing interface
        # alone is insufficient evidence that this is the expected plug-in.
        image=dll.read_bytes()
        for guid,count in [('eb533d5d-2db6-40f8-97a9-494692014f07',1),
                           ('e7174cfa-1c9e-48b1-8866-626226bfc258',2 if machine==0xaa64 else 1),
                           ('8d390aac-dc5c-4200-b57f-814d04babab2',1)]:
            original=uuid.UUID(guid).bytes_le
            renamed=bytes([original[0]^0xff])+original[1:]
            assert original not in image and image.count(renamed)==count,(dll,guid)
print('Verified six MFT encoders, eight copy routines and Camera B-frame negotiation')
# Check the three AddReg views independently, including the real video encoder
# category and the exact Qualcomm AFMI attributes tested on elish.
import re
views = [('','','arm64x'), ('_arm32','wowaa32node\\',''), ('_x86','wow6432node\\','x86')]
sections = dict(re.findall(r'^\[([^\]]+)\]\n([^\[]*)', text.lower().replace('\r',''), re.M))
for variant in ('','_54','_75'):
    addreg = re.search(r'^addreg\s*=([^\n]+)', sections['qcdx_inst_base'+variant+'.nt'], re.M)[1]
    for suffix,_,_ in views:
        assert 'qcdx_mftregistration'+suffix in [v.strip() for v in addreg.split(',')]
for suffix,node,arch in views:
    section=sections['qcdx_mftregistration'+suffix]
    entries=[list(map(str.strip,l.split(','))) for l in section.splitlines() if l.startswith('hklm,')]
    base='software\\classes\\'+node
    for clsid,codec,digest in zip(encoders,('h264','hevc'),(
        '4633462552d9424745291a7ea272e15687d629494b04a131f832892009c56b18',
        '7f04101820a10dd9b742ab76f0d90845cd43d6d6c1383aedc8af3ef56e505a59')):
        server=base+'clsid\\{'+clsid+'}\\inprocserver32'
        dll='qcvidenc'+('arm64x' if not node else '')+'mft'+codec+'8280.dll'
        if arch=='x86':
            assert dll+',qcvidencx86mft'+codec+'8280.dll' in text.lower().replace(' ','')
        assert any(r[1]==server and not r[2] and r[-1].endswith('\\'+dll+'"') for r in entries),dll
        mf=base+'mediafoundation\\transforms\\'
        category=mf+'categories\\f79eac7d-e545-4387-bdee-d647d7bde42a\\'+clsid
        assert sum(r[1]==category for r in entries)==1,category
        reg={r[2]:r[3:] for r in entries if r[1]==mf+clsid}
        assert reg['']==['','%qc_encode_'+codec+'%'] and reg['mftflags']==['%reg_dword%','00000004']
        def binary(key):
            assert reg[key][0]=='%reg_binary%'
            return bytes.fromhex(''.join(reg[key][1:]))
        assert hashlib.sha256(binary('attributes')).hexdigest()==digest,(node,codec)
        tail=bytes.fromhex('00001000800000aa00389b71')
        video=b'vids'+tail
        assert binary('inputtypes')==video+b'NV12'+tail
        output=binary('outputtypes')
        assert len(output)==64 and output[:48]==video+codec.upper().encode()+tail+video
print('Verified H.264/HEVC hardware MFT registration for ARM64X, ARM32 and x86')
py(q/'clock_table.py',gpu,os.getenv('ELISH_GPU_MHZ','670'))
assert 'qcdxwsaum.img' not in text.lower() and not (gpu/'qcdxwsaum.img').exists()
cp(firmware['a650_zap'],gpu,['a650_zap.b??','a650_zap.mdt'])
shutil.copyfile(firmware['a650_zap']/'a650_zap.elf',gpu/'qcdxkmsuc8280.mbn')
py(q/'join_mdt.py',firmware['venus']/'venus.mdt',gpu/'qcvss8280.mbn')
py(q/'merge_pe.py',vendor/'qcdxkm8280.sys',b/'obj/display.sys',gpu/'qcdxkm8280.sys')
py(q/'check_merged.py',vendor/'qcdxkm8280.sys',b/'obj/display.sys',gpu/'qcdxkm8280.sys')
cp(b/'obj',diagnostics/'elish-qcdx',['frequency.exe','encode.exe','readback*.exe','d12-*.exe','display-state.exe','present-check.exe','fps-check.exe'])
package_npu()



# Compare loadable sections without depending on another checkout or its signatures.
checked=set()
for key,expected in locked['validated_sections'].items():
    with pefile.PE(str(out/key)) as image:
        actual=[[s.Name.hex(),s.VirtualAddress,hashlib.sha256(s.get_data()).hexdigest()] for s in image.sections]
    assert actual==expected, key
    checked.add(key)
assert checked=={p.relative_to(out).as_posix() for group in ('qcsmmu-main','qcsmmu-gpu','qcpil','qcgpio','qci2c','qcsyscache') for p in (out/group).glob('*.sys')}
