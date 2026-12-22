#!/usr/bin/env python3
"""WiiU-PORT-LAB: the functions the program compiles through wpl-le, for wpl-le -wpl-protos.

With -wpl-window a pointer in a register is a host address and a 32-bit integer is a game address. Between
functions of the program, the pass passes and returns pointers as game addresses (the same bits as an int), so a
declaration that disagrees with the definition (`extern void *F(...)` for `s32 F(...)`) or a callback called
through another type (`(void *)i` for an `s32` parameter) is harmless. Calls to anything else (the C library, the
native wrappers) keep host pointers, and so do the program's functions that native code calls back: those passed
by address to a function the program does not define (qsort, pthread_create, atexit...). The table says which is
which.

  protos.py write OUT FILE.bc...   one line per defined function: "name R:P0P1... [native]"
                                   (name@source_filename for a function local to its file)
                                   (p = ptr, i = i32, o = other; native = called back by native code: host ABI)
  protos.py check FILE.bc...       list the declarations that disagree with their definition
"""
import re, subprocess, sys

SIG = re.compile(r"^(define|declare)\b([^@\n]*?)\b(ptr|i\d+|void|float|double|\{[^}\n]*\}|%[\w.]+)\s+@(\"[^\"]+\"|[\w.$]+)\((.*)\)", re.M)

def kind(t):
    return "p" if t == "ptr" else "i" if t == "i32" else "o"

def params(s):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch in "({[<": depth += 1
        if ch in ")}]>": depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip()); cur = ""
        else:
            cur += ch
    if cur.strip(): out.append(cur.strip())
    return "".join(kind(p.split()[0]) for p in out if p != "...")

CALL = re.compile(r"\bcall\b[^@\n]*@(\"[^\"]+\"|[\w.$]+)\((.*)\)", re.M)

def scan(files):
    """defs: key -> sig, where key is the name, or name@source_filename for a function local to its file (the
    program has several `static void start(...)`); the pass builds the same key"""
    defs, decls, calls = {}, {}, []
    for f in files:
        ir = subprocess.run(["llvm-dis", str(f), "-o", "-"], capture_output=True, text=True, check=True).stdout
        src = re.search(r'^source_filename = "(.*)"$', ir, re.M).group(1)
        local = set()
        for k, linkage, ret, name, ps in SIG.findall(ir):
            sig = kind(ret) + ":" + params(ps)
            name = name.strip('"')
            if k == "define":
                if re.search(r"\b(internal|private)\b", linkage):
                    local.add(name)
                    name = f"{name}@{src}"
                defs.setdefault(name, sig)
            else:
                decls.setdefault(name, []).append((f, sig))
        for callee, args in CALL.findall(ir):
            callee = callee.strip('"')
            fns = [n.strip('"') for n in re.findall(r"@(\"[^\"]+\"|[\w.$]+)", args)]
            calls.append((f"{callee}@{src}" if callee in local else callee, [f"{n}@{src}" if n in local else n for n in fns]))
    return defs, decls, calls

def called_back(defs, calls):
    """defined functions passed by address to a function the program does not define (or to main's caller)"""
    out = {"main"}
    for callee, fns in calls:
        if callee in defs or callee.startswith("llvm."):
            continue
        out.update(n for n in fns if n in defs)
    return out

def differs(a, b):
    """positions where one says p and the other i"""
    (ra, pa), (rb, pb) = a.split(":"), b.split(":")
    pos = ["ret"] if {ra, rb} == {"p", "i"} else []
    return pos + [f"arg{i}" for i, (x, y) in enumerate(zip(pa, pb)) if {x, y} == {"p", "i"}]

def main():
    if len(sys.argv) < 3 or sys.argv[1] not in ("write", "check"):
        raise SystemExit(__doc__)
    if sys.argv[1] == "write":
        defs, decls, calls = scan(sys.argv[3:])
        back = called_back(defs, calls)
        with open(sys.argv[2], "w") as o:
            for name in sorted(defs):
                o.write(f"{name} {defs[name]}{' native' if name in back else ''}\n")
        n = sum(1 for name, ds in decls.items() if name in defs for _, s in ds if differs(s, defs[name]))
        print(f"protos: {len(defs)} functions ({len(back)} called back by native code: "
              f"{' '.join(sorted(back))[:300]}), {n} declarations disagree with their definition -> {sys.argv[2]}")
    else:
        defs, decls, _ = scan(sys.argv[2:])
        n = 0
        for name, ds in sorted(decls.items()):
            for f, s in ds:
                if name in defs and differs(s, defs[name]):
                    n += 1
                    print(f"{name}: defined {defs[name]}, declared {s} in {f}: {' '.join(differs(s, defs[name]))}")
        print(f"total: {n}")

if __name__ == "__main__":
    main()
