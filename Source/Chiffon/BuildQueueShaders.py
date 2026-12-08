"""Build the native D3D12 kernels from the same solver source as the RDG shaders."""
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
from pathlib import Path
import re
import subprocess
import sys
import tempfile

dxc, source, output = map(Path, sys.argv[1:])
output.mkdir(parents=True, exist_ok=True)
passes_header = Path(__file__).parent / "Private" / "ChiffonSimulationPasses.h"
files = [Path(__file__), passes_header, *sorted(source.glob("*.us?"))]
signature = sha256(b"".join(p.read_bytes() for p in files) + str(dxc).encode()
                   + str(dxc.stat().st_mtime_ns).encode()).hexdigest()
stamp = output / "ChiffonQueue.hash"
if (stamp.exists() and stamp.read_text() == signature and
        all((output / f"ChiffonQueue{x}.inl").exists() for x in ("Code", "Bindings", "Constants"))):
    sys.exit(0)


def expand(path):
    code = path.read_text(encoding="utf-8-sig").replace('#include "/Engine/Private/Common.ush"', "")
    return re.sub(r'#include "/Plugin/Chiffon/Private/([^"]+)"', lambda m: expand(source / m[1]), code)


# Pass numbers come from the C++ pass list; the shader and the rules below use the names.
PASS = {name: int(index) for index, name in re.findall(r"X\((\d+), (\w+)\)", passes_header.read_text())}
PASS_DEFINES = [f"-DCJ_PASS_{name}={index}" for name, index in PASS.items()]


def valid(p, flags):
    compact, candidates, stiffness, fused = flags
    def is_pass(*names):
        return p in (PASS[n] for n in names)
    return ((not compact or is_pass("Hash", "TriangleContact", "RefreshFaces")) and
            (not candidates or is_pass("Hash", "TriangleContact", "RefreshFaces") or is_pass("ParticleFinish") and fused) and
            (not stiffness or is_pass("Jacobi", "Colored")) and (not fused or is_pass("ParticleFinish")))


def write(name, contents):
    path = output / ("ChiffonQueue" + name + ".inl")
    if not path.exists() or path.read_text() != contents:
        path.write_text(contents)


names = ["CJ_COMPACT_COLLISION", "CJ_CANDIDATE_CACHE", "CJ_EARLY_STIFFNESS", "CJ_FUSE_CONTACTS"]
sim = expand(source / "ChiffonSimulation.usf")
scalars = re.compile(r"^(uint|float|float3) (\w+);[ \t]*$", re.M)
fields = scalars.findall(sim)
cb = "cbuffer Frame : register(b0) {\n" + "".join(
    f" {t} {n} : packoffset(c{i});\n" for i, (t, n) in enumerate(fields)) + "};\n"
# The editor preview grab parameters exist only in editor builds (#if WITH_EDITOR in FParameters);
# no solver pass reads them, so other builds leave their constants unset.
def copy_constant(i, n):
    line = f"FMemory::Memcpy(Dst + {16*i}, &P.{n}, sizeof(P.{n}));\n"
    return f"#if WITH_EDITOR\n{line}#endif\n" if n.startswith("PreviewGrab") else line
constants = "".join(copy_constant(i, n) for i, (_, n) in enumerate(fields))
with tempfile.TemporaryDirectory(dir=output) as temp:
    work = Path(temp)
    (work / "Solver.hlsl").write_text(cb + scalars.sub("", sim))
    root = 'CBV(b0,flags=DATA_VOLATILE),DescriptorTable(SRV(t0,numDescriptors=32,flags=DESCRIPTORS_VOLATILE|DATA_VOLATILE)),DescriptorTable(UAV(u0,numDescriptors=32,flags=DESCRIPTORS_VOLATILE|DATA_VOLATILE))'
    (work / "Root.hlsl").write_text(f'#define ROOT "{root}"\n')
    subprocess.run([dxc, "-T", "rootsig_1_1", "-E", "ROOT", work / "Root.hlsl", "-Fo", work / "Root.bin"], check=True)

    SKIN_PASS = 63

    def compile_shader(pair):
        p, bits = pair
        key = p + 64 * bits
        binary = work / f"{key}.dxil"
        asm = work / f"{key}.asm"
        args = [f"-D{k}={(bits >> i) & 1}" for i, k in enumerate(names)]
        subprocess.run([dxc, "-T", "cs_6_0", "-E", "MainCS", f"-DCJ_PASS={p}", *PASS_DEFINES, "-DCHIFFON_THREAD_GROUP_SIZE=64",
                        "-DCHIFFON_CONTACT_SLOTS=12", "-DCHIFFON_EDGE_CONTACT_SLOTS=4", "-DCHIFFON_EDGE_MAX_CANDIDATES=256",
                        *args, source / "ChiffonQueueSkin.usf" if p == SKIN_PASS else work / "Solver.hlsl",
                        "-Fo", binary, "-Fc", asm, "-Qstrip_debug"], check=True)
        bindings = []
        for name, kind, slot in re.findall(r"^; (\w+)\s+(?:texture|UAV)\s+.*?\s+([tu])(\d+)\s+1\s*$", asm.read_text(), re.M):
            if int(slot) >= 32:
                raise ValueError(f"{name} exceeds descriptor table")
            if p != SKIN_PASS:
                bindings.append(f"  ChiffonQueue::Bind(P.{name}, {slot});\n")
        if p != SKIN_PASS and not bindings:
            raise ValueError(f"No reflected resource bindings for pass {p}")
        return key, binary.read_bytes(), "".join(bindings)

    assert max(PASS.values()) < SKIN_PASS
    variants = [(p, bits) for p in sorted(PASS.values()) for bits in range(1 << len(names))
                if valid(p, [(bits >> i) & 1 for i in range(len(names))])] + [(SKIN_PASS, 0)]
    with ThreadPoolExecutor(6) as pool:
        shaders = list(pool.map(compile_shader, variants))
    shaders.append((-1, (work / "Root.bin").read_bytes(), ""))
    code, cases, bindings = [], [], []
    for key, blob, bind in shaders:
        name = "Root" if key < 0 else f"Shader{key}"
        data = [",".join(str(b) for b in blob[i:i+64]) for i in range(0, len(blob), 64)]
        code.append(f"static const uint8 {name}[] = {{\n" + ",\n".join(data) + "\n};\n")
        cases.append(f"case {key}: return MakeArrayView({name});\n")
        if key not in (-1, SKIN_PASS):
            bindings.append(f"case {key}:\n{bind}  break;\n")
    write("Code", "".join(code) + "static TConstArrayView<uint8> GetCode(int32 Key) {\nswitch (Key) {\n" +
          "".join(cases) + "default: checkNoEntry(); return {}; } }\n")
    write("Bindings", "".join(bindings))
    write("Constants", f"static_assert({16*len(fields)} <= ChiffonQueue::ConstantBytes);\n" + constants)
    stamp.write_text(signature)
