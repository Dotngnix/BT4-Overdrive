#!/usr/bin/env python3
"""WiiU-PORT-LAB: compile the BT4 decomp's renderer shaders for the Wii U's GPU (Latte), offline, with CafeGLSL.

The decomp's shaders (port/src/gs/shaders/*.vert, *.frag) are Vulkan GLSL 4.50 for SDL_GPU. The Wii U has no shader
compiler on the console, so they are compiled here at build time to GFD files (.gsh) that a GX2 backend loads.
Also gs.frag's variants gsnz.frag (NO_FRAG_DEPTH) and gswb.frag (+ GS_BLOCK), as port/tools/undefined.py makes them,
and the lab's own shaders in ports/bt4/wiiu/shaders (present.frag: the GX2 back end's present).
The translation is the one gs_gl.c makes for OpenGL, minus what GLSL 4.50 on Mesa accepts as it is:

  - layout(set = N, binding = M)  ->  layout(binding = M)
      SDL_GPU's sets: 0 = vertex samplers, 1 = vertex uniform blocks, 2 = fragment samplers, 3 = fragment uniform
      blocks. GX2 binds samplers and uniform blocks per stage, so the set is implied by the stage; the binding stays
      the slot (GX2SetPixelTexture/GX2SetPixelSampler, GX2SetVertexUniformBlock/GX2SetPixelUniformBlock).
  - gl_VertexIndex  ->  gl_VertexID
  - layout(depth_less) on gl_FragDepth: kept if CafeGLSL takes it, removed otherwise (the same fallback as gs_gl.c).

Every shader is compiled with --uniform-mode block: GX2 uses one uniform mode for both stages of a draw, and the
decomp's shaders use uniform blocks.

  shaders_gx2.py [--decomp DIR] [--out DIR] [--compiler PATH] [-v]
    DIR defaults: ~/.cache/wpl/bt4 and DIR/port/build/wiiu/shaders. PATH: $CAFEGLSL, else what
    scripts/get-cafeglsl.sh installed, else glslcompiler on PATH.
    Writes <name>.<vert|frag>.gsh, the translated sources (<name>.<ext>.glsl), report.txt (the compiler's warnings
    and, with -v, the R600 disassembly); exit status 1 if a shader does not compile.
"""
import argparse, os, pathlib, re, shutil, subprocess, sys


def translate(src, depth_less=True):
    out = re.sub(r"layout\s*\(\s*set\s*=\s*\d+\s*,\s*binding\s*=\s*(\d+)\s*\)", r"layout(binding = \1)", src)
    out = out.replace("gl_VertexIndex", "gl_VertexID")
    if not depth_less:
        out = re.sub(r"^\s*layout\s*\(\s*depth_less\s*\)[^\n]*\n", "", out, flags=re.M)
    return out


def compile_one(compiler, kind, glsl, gsh, verbose):
    cmd = [compiler, "-vs" if kind == "vert" else "-ps", str(glsl), "-o", str(gsh), "--uniform-mode", "block"]
    if verbose:
        cmd.append("-v")
    gsh.unlink(missing_ok=True)
    r = subprocess.run(cmd, capture_output=True, text=True)
    return r.returncode == 0 and gsh.exists() and gsh.stat().st_size > 0, (r.stdout + r.stderr).strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--decomp", default=os.path.expanduser("~/.cache/wpl/bt4"))
    ap.add_argument("--out")
    default = os.path.expanduser("~/.local/share/wiiu-port-lab/cafeglsl/bin/glslcompiler")  # scripts/get-cafeglsl.sh
    ap.add_argument("--compiler", default=os.environ.get("CAFEGLSL") or (default if os.path.exists(default) else shutil.which("glslcompiler")))
    ap.add_argument("-v", action="store_true", help="add the R600 disassembly to report.txt")
    a = ap.parse_args()
    if not a.compiler or not os.path.exists(a.compiler):
        sys.exit("CafeGLSL's glslcompiler not found: run scripts/get-cafeglsl.sh (or set CAFEGLSL=/path/to/glslcompiler)")
    src_dir = pathlib.Path(a.decomp) / "port/src/gs/shaders"
    out = pathlib.Path(a.out) if a.out else pathlib.Path(a.decomp) / "port/build/wiiu/shaders"
    out.mkdir(parents=True, exist_ok=True)
    report, failed = [], []
    sources = [(f, f.read_text()) for f in sorted(src_dir.glob("*.vert")) + sorted(src_dir.glob("*.frag"))]
    # gs.frag's two variants, made as the decomp's port/tools/undefined.py makes them (gsnz.frag, gswb.frag)
    gs = (src_dir / "gs.frag").read_text()
    sources.append((src_dir / "gsnz.frag", gs.replace("\n", "\n#define NO_FRAG_DEPTH\n", 1)))
    sources.append((src_dir / "gswb.frag", gs.replace("\n", "\n#define NO_FRAG_DEPTH\n#define GS_BLOCK\n", 1)))
    lab = pathlib.Path(__file__).resolve().parent / "shaders"  # the GX2 back end's own (WiiU-PORT-LAB)
    sources += [(f, f.read_text()) for f in sorted(lab.glob("*.vert")) + sorted(lab.glob("*.frag"))]
    for f, src in sources:
        kind = f.suffix[1:]
        glsl = out / f"{f.stem}.{kind}.glsl"
        gsh = out / f"{f.stem}.{kind}.gsh"
        glsl.write_text(translate(src))
        ok, log = compile_one(a.compiler, kind, glsl, gsh, a.v)
        note = ""
        if not ok and "depth_less" in src:
            glsl.write_text(translate(src, depth_less=False))
            ok, log = compile_one(a.compiler, kind, glsl, gsh, a.v)
            note = " (without layout(depth_less))"
        size = gsh.stat().st_size if ok else 0
        line = f"{f.name:16} {'OK  ' if ok else 'FAIL'} {size:6} bytes{note}"
        print(line)
        report.append(line + ("\n" + log if log else "") + "\n")
        if not ok:
            failed.append(f.name)
    (out / "report.txt").write_text("\n".join(report))
    print(f"shaders: {len(report) - len(failed)}/{len(report)} compiled -> {out}" + (f"; failed: {' '.join(failed)}" if failed else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
