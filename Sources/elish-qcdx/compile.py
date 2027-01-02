"""Build the ARM64 display continuation and the elish SoC drivers."""
import os, subprocess, sys, shutil
from pathlib import Path
root = Path(__file__).resolve().parents[2]
out = Path(sys.argv[1]).resolve()
out.mkdir(parents=True, exist_ok=True)
kits = Path(os.environ['ProgramFiles(x86)'])/'Windows Kits/10'
ver = max((d.name for d in (kits/'Include').glob('10.*') if (d/'km/ntddk.h').exists()),key=lambda v:tuple(map(int,v.split('.'))))
inc,lib = kits/'Include'/ver,kits/'Lib'/ver/'km/arm64'

clang = shutil.which('clang-23') or 'clang'
for img,entry,folder,sources in [('elish-npu','FxDriverEntry','elish-npu',['pnp','cdsp_service','elish_cdsp','cdsp_rpc','ml_device']),('display','ElishEntry','elish-qcdx',['display','vidpwr','elishgpu'])]:
    if '--npu-only' in sys.argv and img!='elish-npu': continue
    if '--display-only' in sys.argv and img!='display': continue
    objects=[]
    flags=[]
    if img == 'elish-npu':
        wdf=kits/'Lib/wdf/kmdf/arm64/1.31'
        objects.extend([wdf/'WdfDriverEntry.lib',wdf/'WdfLdr.lib'])
        flags=['-isystem',kits/'Include/wdf/kmdf/1.31','-DKMDF_VERSION_MAJOR=1','-DKMDF_VERSION_MINOR=31']
    for unit in sources:
        obj=out/(unit+'.obj'); objects.append(obj)
        subprocess.run([clang,*flags,'--target=aarch64-pc-windows-msvc','-ffreestanding','-funwind-tables','-fno-stack-protector','-O2','-D_KERNEL_MODE','-D_ARM64_','-DARM64','-DWINNT','-D_WIN32_WINNT=0x0A00','-DNTDDI_VERSION=0x0A000010','-fms-extensions','-fms-compatibility','-D__ptr32=','-D__ptr64=','-DELISH_MERGED',*{'vidpwr':['-DDriverEntry=VidPwrEntry'],'elishgpu':['-DDriverEntry=GpuPwrEntry']}.get(unit,[]),'-Wno-ignored-pragma-intrinsic','-Wno-pragma-pack','-Wno-ignored-attributes','-Wno-multichar','-Werror=implicit-function-declaration',*[v for d in ('km','km/crt','shared','um') for v in ('-isystem',inc/d)],'-c',root/'Sources'/folder/(unit+'.c'),'-o',obj],check=True)
    linker=['ld.lld.exe','-flavor','link']
    if img!='display':
        vswhere=Path(os.environ['ProgramFiles(x86)'])/'Microsoft Visual Studio/Installer/vswhere.exe'
        vs=Path(subprocess.check_output([vswhere,'-latest','-products','*','-requires','Microsoft.VisualStudio.Component.VC.Tools.ARM64','-property','installationPath'],text=True).strip())
        paths=sorted((vs/'VC/Tools/MSVC').glob('*/bin/Hostx64/arm64/link.exe'))
        if not paths: raise RuntimeError('MSVC ARM64 linker required for NPU')
        linker=[paths[-1],'/incremental:no','/release','/guard:cf']
    subprocess.run([*linker,'/tsaware:no','/nologo','/driver','/subsystem:native,10.00','/dynamicbase','/nxcompat','/machine:arm64','/entry:'+entry,'/nodefaultlib','/out:'+str(out/(img+'.sys')),*objects,*[lib/(n+'.lib') for n in ('ntoskrnl','hal','ntstrsafe','libcntpr','bufferoverflowfastfailk','wdmsec')]],check=True)




if '--npu-only' in sys.argv: sys.exit(0)
subprocess.run(['aarch64-w64-mingw32-clang','-O2',root/'Sources/elish-qcdx/readback.c','-o',out/'readback.exe','-ld3d11','-ldxgi','-ldxguid'],check=True)

subprocess.run(['aarch64-w64-mingw32-clang','-O2',root/'Sources/elish-qcdx/frequency.c','-o',out/'frequency.exe','-ld3d11','-ldxgi','-ldxguid','-ld3dcompiler_47'],check=True)
subprocess.run(['aarch64-w64-mingw32-clang++','-O2','-static',root/'Sources/elish-qcdx/tools/display-state.cpp','-o',out/'display-state.exe','-ldxgi','-ldxguid'],check=True)
subprocess.run(['aarch64-w64-mingw32-clang++','-O2','-static',root/'Sources/elish-qcdx/tools/present-check.cpp','-o',out/'present-check.exe','-ld3d11','-ldxgi','-ldxguid','-ldwmapi'],check=True)
subprocess.run(['aarch64-w64-mingw32-clang','-O2',root/'Sources/elish-qcdx/tools/fps-check.c','-o',out/'fps-check.exe'],check=True)
if '--display-only' not in sys.argv: subprocess.run(['aarch64-w64-mingw32-clang','-O2',root/'Sources/elish-npu/npu.c','-o',out/'npu.exe'],check=True)
subprocess.run(['aarch64-w64-mingw32-clang++','-O2','-static','-municode',root/'Sources/elish-qcdx/tools/encode.cpp','-o',out/'encode.exe','-lole32','-lmfplat','-lmfuuid'],check=True)
for cpu,target in [('x86','i686'),('arm32','armv7')]:
    subprocess.run([target+'-w64-mingw32-clang','-O2',root/'Sources/elish-qcdx/readback.c','-o',out/('readback-'+cpu+'.exe'),'-ld3d11','-ldxgi','-ldxguid'],check=True)
    subprocess.run([target+'-w64-mingw32-clang','-O2','-fno-builtin','-Wno-ignored-pragmas','-nostartfiles',
                    '-Wl,-e,'+('_start' if cpu=='x86' else 'start'),root/'Sources/elish-qcdx/upstream/tests/d12.c',
                    '-o',out/('d12-'+cpu+'.exe'),'-ld3d12','-ld3dcompiler','-ldxgi','-ldxguid','-luser32'],check=True)
