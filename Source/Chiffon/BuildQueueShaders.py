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
files = [Path(__file__), *sorted(source.glob("*.us?"))]
signature = sha256(b"".join(p.read_bytes() for p in files) + str(dxc).encode()
                   + str(dxc.stat().st_mtime_ns).encode()).hexdigest()
stamp = output / "ChiffonQueue.hash"
if (stamp.exists() and stamp.read_text() == signature and
        all((output / f"ChiffonQueue{x}.inl").exists() for x in ("Code", "Bindings", "Constants"))):
    sys.exit(0)


def expand(path):
    code = path.read_text(encoding="utf-8-sig").replace('#include "/Engine/Private/Common.ush"', "")
    return re.sub(r'#include "/Plugin/Chiffon/Private/([^"]+)"', lambda m: expand(source / m[1]), code)


def valid(p, flags):
    compact, candidates, stiffness, contacts, regions, late, fused = flags
    return ((not compact or p in (10, 11, 19, 20)) and
            (not candidates or p in (10, 11, 19) or p == 47 and fused) and
            (not stiffness or p in (2, 4)) and (not contacts or p == 24) and
            (not regions or p in (24, 33) and not contacts) and
            (not late or p == 24 and not regions and not contacts) and (not fused or p == 47))


def write(name, contents):
    path = output / ("ChiffonQueue" + name + ".inl")
    if not path.exists() or path.read_text() != contents:
        path.write_text(contents)


names = ["CJ_COMPACT_COLLISION", "CJ_CANDIDATE_CACHE", "CJ_EARLY_STIFFNESS", "CJ_CONTACT_CACHE",
         "CJ_CONTACT_REGIONS", "CJ_LATE_NEIGHBORS", "CJ_FUSE_CONTACTS"]
sim = expand(source / "ChiffonSimulation.usf")
scalars = re.compile(r"^(uint|float|float3) (\w+);[ \t]*$", re.M)
fields = scalars.findall(sim)
cb = "cbuffer Frame : register(b0) {\n" + "".join(
    f" {t} {n} : packoffset(c{i});\n" for i, (t, n) in enumerate(fields)) + "};\n"
constants = "".join(f"FMemory::Memcpy(Dst + {16*i}, &P.{n}, sizeof(P.{n}));\n" for i, (_, n) in enumerate(fields))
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
        subprocess.run([dxc, "-T", "cs_6_0", "-E", "MainCS", f"-DCJ_PASS={p}", "-DCHIFFON_THREAD_GROUP_SIZE=64",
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

    variants = [(p, bits) for p in range(SKIN_PASS) for bits in range(128)
                if valid(p, [(bits >> i) & 1 for i in range(7)])] + [(SKIN_PASS, 0)]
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
