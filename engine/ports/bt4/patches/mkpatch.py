#!/usr/bin/env python3
"""WiiU-PORT-LAB: write the next patch of the BT4 decomp from the working checkout. GPL-3.0.

  mkpatch.py NAME "first line of the description" [more lines...] -- FILE [FILE...]

FILE is relative to the decomp's checkout (~/.cache/wpl/bt4), e.g. port/src/gs/gs_core.c. For each file the base
is the checkout's HEAD with every existing patch of this folder applied in order; the new patch is the difference
between that and the working file (so it applies after the others). Line endings are kept as they are (CRLF files
stay CRLF). Prints the new patch's name.
"""
import glob
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.environ.get("WPL_BT4_BUILD", os.path.expanduser("~/.cache/wpl/bt4"))


def head(f):
    """the file as the decomp's commit has it; empty for a file the patches add"""
    r = subprocess.run(["git", "-C", ROOT, "show", "HEAD:" + f], capture_output=True)
    return r.stdout if r.returncode == 0 else b""


def main(argv):
    if "--" not in argv or len(argv) < 4:
        print(__doc__)
        return 2
    k = argv.index("--")
    name, desc, files = argv[0], argv[1:k], argv[k + 1:]
    patches = sorted(glob.glob(os.path.join(HERE, "[0-9][0-9][0-9][0-9]-*.patch")))
    number = int(os.path.basename(patches[-1])[:4]) + 1 if patches else 1
    out_path = os.path.join(HERE, "%04d-%s.patch" % (number, name))
    body = b""
    with tempfile.TemporaryDirectory() as t:
        for f in files:
            base = head(f)
            a = os.path.join(t, "a", f)
            os.makedirs(os.path.dirname(a), exist_ok=True)
            open(a, "wb").write(base)
        for p in patches:
            touched = [l.split()[1][2:] for l in open(p, errors="replace") if l.startswith("+++ ")]
            if any(f in touched for f in files):
                r = subprocess.run(["patch", "-s", "-p1", "--binary", "-d", os.path.join(t, "a"), "-i", p], capture_output=True, text=True)
                # (a patch also touching files not asked for fails on those: only the asked ones matter)
                for f in files:
                    if f in touched and ("can't find file" in r.stdout + r.stderr and f in r.stdout + r.stderr):
                        print("mkpatch: %s: %s" % (os.path.basename(p), r.stdout + r.stderr))
                        return 1
        for f in files:
            d = subprocess.run(["diff", "-u", "--label", "a/" + f, "--label", "b/" + f, os.path.join(t, "a", f), os.path.join(ROOT, f)],
                               capture_output=True).stdout
            body += d
    if not body:
        print("mkpatch: no difference")
        return 1
    with open(out_path, "wb") as fp:
        fp.write(("WiiU-PORT-LAB: " + "\n".join(desc) + "\n\n").encode())
        fp.write(body)
    # check: applies on top of the others
    with tempfile.TemporaryDirectory() as t:
        for f in files:
            a = os.path.join(t, f)
            os.makedirs(os.path.dirname(a), exist_ok=True)
            open(a, "wb").write(head(f))
        for p in patches + [out_path]:
            touched = [l.split()[1][2:] for l in open(p, errors="replace") if l.startswith("+++ ")]
            if any(f in touched for f in files):
                subprocess.run(["patch", "-s", "-p1", "--binary", "-d", t, "-i", p], capture_output=True)
        for f in files:
            if open(os.path.join(t, f), "rb").read() != open(os.path.join(ROOT, f), "rb").read():
                print("mkpatch: %s does not rebuild %s" % (out_path, f))
                return 1
    print(out_path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
