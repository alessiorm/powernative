#!/usr/bin/env python3
# Regenerates vka_ndsr_fsr.h and vka_ndsr_sgsr.h, the SPIR-V of the neural upscaler's stand-ins (vka_draw.c, DM_VK_NDSR), from fsr/ and sgsr/ with the NDK's glslc, as their
# comments say, and writes the passes' interface into each (fsr/ndsr_out.h NDSR_ABI) as VKA_NDSR_FSR_ABI / VKA_NDSR_SGSR_ABI: vka_draw.c takes the network's rectangles and
# RGBA8 outputs only when both headers are of interface 2 or later, so the host code and the passes that read them come on together. Both headers are made before either is written,
# so a failed run leaves the pair as it was. Run it from anywhere after changing a pass; --check compares instead of writing (exit 1 when a header differs). glslc: $GLSLC,
# else the NDK's (shader-tools, under $ANDROID_NDK_HOME or $ANDROID_HOME/ndk/<newest>), else PATH; spirv-val beside it checks each module when it is there (through a
# temporary file of the run's own: concurrent runs do not share one)
import argparse, glob, os, re, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
FSR1 = os.path.join(REPO, "dm", "third_party", "fidelityfx-fsr1")

FSR_HEAD = """// SPIR-V of FSR 1 in place of a game's neural upscaler (vka_draw.c, DM_VK_NDSR): AMD's EASU and RCAS as compute shaders, each with its stores (fsr/ndsr_out.h): into a
// B10G11R11 image (no define), the RGBA16F intermediate (-DNDSR_MID), packed words through an R32_UINT view (-DNDSR_PACKED), RGBA8 (-DNDSR_RGBA8) or RGB10A2 (-DNDSR_RGB10). Made from dm/gfx/vk_android/fsr/ with the
// NDK's glslc and AMD's headers (dm/third_party/fidelityfx-fsr1) by dm/gfx/vk_android/ndsr_spv.py:
//   glslc -O --target-env=vulkan1.1 -I dm/third_party/fidelityfx-fsr1 [-D<define>] -mfmt=num dm/gfx/vk_android/fsr/<shader> -o -
//   vka_ndsr_easu ndsr_easu.comp; vka_ndsr_easu_mid ndsr_easu.comp -DNDSR_MID; vka_ndsr_easu_packed ndsr_easu.comp -DNDSR_PACKED;
//   vka_ndsr_rcas ndsr_rcas.comp; vka_ndsr_rcas_packed ndsr_rcas.comp -DNDSR_PACKED; vka_ndsr_easu_rgba8 ndsr_easu.comp -DNDSR_RGBA8; vka_ndsr_rcas_rgba8 ndsr_rcas.comp -DNDSR_RGBA8"""
SGSR_HEAD = """// SPIR-V of Qualcomm's Snapdragon Game Super Resolution 1 in place of a game's neural upscaler (vka_draw.c, DM_VK_NDSR=4): one compute pass with FSR's stores
// (fsr/ndsr_out.h): into a B10G11R11 image (no define), packed words through an R32_UINT view (-DNDSR_PACKED), RGBA8 (-DNDSR_RGBA8) or RGB10A2 (-DNDSR_RGB10). Made from dm/gfx/vk_android/sgsr/ndsr_sgsr.comp
// (BSD-3-Clause, Qualcomm Innovation Center: its licence is in the source and in android/NOTICE.md) with the NDK's glslc by dm/gfx/vk_android/ndsr_spv.py:
//   glslc -O --target-env=vulkan1.1 [-DNDSR_PACKED] -mfmt=num dm/gfx/vk_android/sgsr/ndsr_sgsr.comp -o -
//   vka_ndsr_sgsr; vka_ndsr_sgsr_packed -DNDSR_PACKED; vka_ndsr_sgsr_rgba8 -DNDSR_RGBA8"""
NPU_HEAD = """// SPIR-V of the two passes around the game's own upscaler network on an NPU (vka_tpu.c, DM_VK_NDSR=5): npu/ndsr_in.comp, the network's input, and npu/ndsr_mix.comp, its result
// mixed into the picture, with FSR's stores (fsr/ndsr_out.h). Made with the NDK's glslc by dm/gfx/vk_android/ndsr_spv.py"""
# (header, its interface macro, its comment, [(array, source, defines)], include AMD's headers)
HEADERS = [
    ("vka_ndsr_fsr.h", "VKA_NDSR_FSR_ABI", FSR_HEAD, [("vka_ndsr_easu", "fsr/ndsr_easu.comp", []), ("vka_ndsr_easu_mid", "fsr/ndsr_easu.comp", ["NDSR_MID"]),
                                  ("vka_ndsr_easu_packed", "fsr/ndsr_easu.comp", ["NDSR_PACKED"]), ("vka_ndsr_easu_rgba8", "fsr/ndsr_easu.comp", ["NDSR_RGBA8"]),
                                  ("vka_ndsr_rcas", "fsr/ndsr_rcas.comp", []), ("vka_ndsr_rcas_packed", "fsr/ndsr_rcas.comp", ["NDSR_PACKED"]),
                                  ("vka_ndsr_rcas_rgba8", "fsr/ndsr_rcas.comp", ["NDSR_RGBA8"]),
                                  ("vka_ndsr_easu_rgb10", "fsr/ndsr_easu.comp", ["NDSR_RGB10"]),
                                  ("vka_ndsr_rcas_rgb10", "fsr/ndsr_rcas.comp", ["NDSR_RGB10"])], True),
    ("vka_ndsr_sgsr.h", "VKA_NDSR_SGSR_ABI", SGSR_HEAD, [("vka_ndsr_sgsr", "sgsr/ndsr_sgsr.comp", []), ("vka_ndsr_sgsr_packed", "sgsr/ndsr_sgsr.comp", ["NDSR_PACKED"]),
                                    ("vka_ndsr_sgsr_rgba8", "sgsr/ndsr_sgsr.comp", ["NDSR_RGBA8"]),
                                    ("vka_ndsr_sgsr_rgb10", "sgsr/ndsr_sgsr.comp", ["NDSR_RGB10"])], False),
    ("vka_ndsr_npu.h", "VKA_NDSR_NPU_ABI", NPU_HEAD, [("vka_ndsr_npu_in", "npu/ndsr_in.comp", []), ("vka_ndsr_npu_mix", "npu/ndsr_mix.comp", []), ("vka_ndsr_npu_mix_packed", "npu/ndsr_mix.comp", ["NDSR_PACKED"]),
                                  ("vka_ndsr_npu_mix_rgba8", "npu/ndsr_mix.comp", ["NDSR_RGBA8"]), ("vka_ndsr_npu_mix_rgb10", "npu/ndsr_mix.comp", ["NDSR_RGB10"])], False),
]


def find_glslc():
    if os.environ.get("GLSLC"):
        return os.environ["GLSLC"]
    ndks = []
    if os.environ.get("ANDROID_NDK_HOME"):
        ndks.append(os.environ["ANDROID_NDK_HOME"])
    for sdk in (os.environ.get("ANDROID_HOME"), os.environ.get("ANDROID_SDK_ROOT"), os.path.join(os.environ.get("LOCALAPPDATA", ""), "Android", "Sdk")):
        if sdk:
            ndks += sorted(glob.glob(os.path.join(sdk, "ndk", "*")), key=lambda p: [int(x) if x.isdigit() else x for x in re.split(r"[.]", os.path.basename(p))], reverse=True)
    for ndk in ndks:
        hit = glob.glob(os.path.join(ndk, "shader-tools", "*", "glslc*"))
        if hit:
            return hit[0]
    return shutil.which("glslc") or sys.exit("ndsr_spv.py: no glslc (set GLSLC, ANDROID_NDK_HOME or ANDROID_HOME)")


def abi():
    m = re.search(r"^#define NDSR_ABI (\d+)", open(os.path.join(HERE, "fsr", "ndsr_out.h"), encoding="utf-8").read(), re.M)
    return int(m.group(1)) if m else sys.exit("ndsr_spv.py: fsr/ndsr_out.h has no NDSR_ABI")


def words(glslc, src, defines, amd):
    cmd = [glslc, "-O", "--target-env=vulkan1.1"] + (["-I", FSR1] if amd else []) + ["-D" + d for d in defines] + ["-mfmt=num", os.path.join(HERE, src), "-o", "-"]
    out = subprocess.run(cmd, check=True, capture_output=True, text=True).stdout
    w = re.findall(r"0x[0-9a-fA-F]{8}", out)
    if not w or w[0].lower() != "0x07230203":
        sys.exit(f"ndsr_spv.py: {src} {defines}: no SPIR-V from glslc")
    val = os.path.join(os.path.dirname(glslc), "spirv-val" + (".exe" if glslc.lower().endswith(".exe") else ""))
    if os.path.exists(val):
        fd, spv = tempfile.mkstemp(prefix="ndsr_spv_", suffix=".spv")   # this run's own file
        try:
            with os.fdopen(fd, "wb") as f:
                f.write(b"".join(int(x, 16).to_bytes(4, "little") for x in w))
            subprocess.run([val, "--target-env", "vulkan1.1", spv], check=True)
        finally:
            os.remove(spv)
    return [x.lower() for x in w]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out-dir", default=HERE)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    check = args.check
    glslc, n, bad = find_glslc(), abi(), 0
    made = []   # both headers first: a glslc or spirv-val failure writes neither
    for name, macro, head, mods, amd in HEADERS:
        out = [head, "#pragma once", "#include <stdint.h>",
               f"#define {macro} {n}   // the passes' interface (fsr/ndsr_out.h NDSR_ABI): vka_draw.c takes the network's rectangles and RGBA8 outputs when both headers say 2 or later"]
        for arr, src, defines in mods:
            w = words(glslc, src, defines, amd)
            out.append(f"static const uint32_t {arr}[] = {{")
            out += [",".join(w[i:i + 4]) + ("," if i + 4 < len(w) else "") for i in range(0, len(w), 4)]
            out.append("};")
        made.append((name, mods, "\n".join(out) + "\n"))
    for name, mods, text in made:
        path = os.path.join(args.out_dir, name)
        old = open(path, encoding="utf-8").read() if os.path.exists(path) else ""
        if check:
            if old != text:
                print(f"{name}: differs from its sources (run dm/gfx/vk_android/ndsr_spv.py)"); bad = 1
            else:
                print(f"{name}: current (interface {n})")
        else:
            with open(path, "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
            print(f"{name}: written (interface {n}, {len(mods)} modules)")
    return bad


if __name__ == "__main__":
    sys.exit(main())
