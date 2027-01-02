"""Build the optional ARM64 TFLite diagnostic with verified external inputs."""
from pathlib import Path
import argparse, hashlib, json, shutil, subprocess, tarfile, urllib.request, pefile

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--deps', type=Path, required=True, help='external dependency/build directory')
parser.add_argument('--llvm', type=Path, required=True, help='llvm-mingw bin directory')
parser.add_argument('--cmake', default='cmake')
parser.add_argument('--jobs', type=int, default=8)
args = parser.parse_args()
deps = args.deps.resolve()
deps.mkdir(parents=True, exist_ok=True)

def fetch(name, url, digest):
    archive = deps / name
    if not archive.exists():
        part = archive.with_suffix(archive.suffix + '.part')
        urllib.request.urlretrieve(url, part)
        if hashlib.file_digest(part.open('rb'), 'sha256').hexdigest() != digest:
            raise RuntimeError('Download SHA256 mismatch: ' + name)
        part.replace(archive)
    if hashlib.file_digest(archive.open('rb'), 'sha256').hexdigest() != digest:
        raise RuntimeError('Cached SHA256 mismatch: ' + name)
    return archive

tf = deps / 'tensorflow-2.17.0'
archive = fetch('tensorflow-v2.17.0.tar.gz',
    'https://codeload.github.com/tensorflow/tensorflow/tar.gz/refs/tags/v2.17.0',
    '9cc4d5773b8ee910079baaecb4086d0c28939f024dd74b33fc5e64779b6533dc')
if not (tf / 'tensorflow/lite/CMakeLists.txt').is_file():
    with tarfile.open(archive) as source:
        source.extractall(deps, filter='data')
headers = deps / 'hexagon-headers'
archive = fetch('hexagon_nn_headers_v1.20.0.9.tgz',
    'https://storage.googleapis.com/mirror.tensorflow.org/storage.cloud.google.com/download.tensorflow.org/tflite/hexagon_nn_headers_v1.20.0.9.tgz',
    'f577b4c150b72e11e9dfb3f9d14f9772ba8fe460f7d65c84a7327ea9bef44d8e')
if not (headers / 'hexagon/hexagon_nn_domains_stub.c').is_file():
    headers.mkdir(exist_ok=True)
    with tarfile.open(archive) as source:
        source.extractall(headers, filter='data')

elementwise = tf / 'tensorflow/lite/kernels/elementwise.cc'
text = elementwise.read_text()
for kind in ('float', 'int32_t'):
    text = text.replace('std::abs<' + kind + '>', '[](' + kind + ' x) { return std::abs(x); }')
elementwise.write_text(text)
build = deps / 'build'
configure = [args.cmake, '-S', str(here), '-B', str(build), '-G', 'Ninja',
    '-DCMAKE_SYSTEM_NAME=Windows', '-DCMAKE_SYSTEM_PROCESSOR=ARM64',
    '-DCMAKE_C_COMPILER=' + (args.llvm.resolve() / 'aarch64-w64-mingw32-clang.exe').as_posix(),
    '-DCMAKE_CXX_COMPILER=' + (args.llvm.resolve() / 'aarch64-w64-mingw32-clang++.exe').as_posix(),
    '-DCMAKE_BUILD_TYPE=Release', '-DTF=' + tf.as_posix(),
    '-DHEXAGON_HEADERS=' + headers.as_posix(), '-DCMAKE_POLICY_VERSION_MINIMUM=3.5']
subprocess.run(configure, check=True)
# CMake fetches these pinned transitive dependencies during configuration.
gemm = build / 'gemmlowp/contrib/CMakeLists.txt'
lines = gemm.read_text().splitlines()
gemm.write_text('\n'.join(line for line in lines if 'add_definitions(/' not in line) + '\n')
ruy = build / 'ruy/ruy/cpuinfo.cc'
text = ruy.read_text()
text = text.replace('switch (cpuinfo_get_uarch(cpuinfo_get_current_uarch_index())->uarch)',
    'const auto* uarch = cpuinfo_get_uarch(cpuinfo_get_current_uarch_index());\n  if (!uarch) return false;\n  switch (uarch->uarch)')
text = text.replace('if (cpuinfo_get_uarch(cpuinfo_get_current_uarch_index())->uarch ==',
    'const auto* uarch = cpuinfo_get_uarch(cpuinfo_get_current_uarch_index());\n  if (!uarch) return false;\n  if (uarch->uarch ==')
ruy.write_text(text)
subprocess.run(configure, check=True)
subprocess.run([args.cmake, '--build', str(build), '--target', 'npubench', '-j', str(args.jobs)], check=True)
out = here.parent / 'tools/bin'
out.mkdir(parents=True, exist_ok=True)
shutil.copyfile(build / 'npubench.exe', out / 'npubench.exe')
manifest = {'TensorFlow': '2.17.0', 'HexagonHeaders': '1.20.0.9',
    'Sources': {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in here.iterdir()
                if p.suffix in ('.c', '.cc', '.h') or p.name == 'CMakeLists.txt'},
    'Binary': hashlib.sha256((out / 'npubench.exe').read_bytes()).hexdigest()}
with pefile.PE(str(out / 'npubench.exe'), fast_load=True) as pe:
    manifest['Sections'] = {s.Name.hex(): hashlib.sha256(s.get_data()).hexdigest() for s in pe.sections}
(out / 'npubench-build.json').write_text(json.dumps(manifest, indent=2) + '\n')
print('Built optional diagnostic:', out / 'npubench.exe')
