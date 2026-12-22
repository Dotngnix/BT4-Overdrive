#!/usr/bin/env python3
"""WiiU-PORT-LAB: bitfields of the BT4 game code for a big-endian build over little-endian memory (wpl-le).

A big-endian compiler numbers bitfields from the most significant bit of their storage unit; the PS2 (and wpl-le's
byte-swapped loads) number them from the least significant bit. For the PPC build only, every storage unit of
bitfields is rewritten with its fields in reverse order (holes become anonymous padding), so that each field gets
the bit position it has on the PS2. 64-bit units are split into two 32-bit units (clang accesses them in 32-bit
pieces on PPC32); a field that crosses bit 32 is reported as an error. Bitfields narrower than int promote to
int either way, so the narrower declared type does not change arithmetic.

  bitfields_le.py --decomp DIR scan             list every bitfield unit (file, struct, LE layout)
  bitfields_le.py --decomp DIR rewrite OUTDIR   write rewritten copies of the affected files under OUTDIR
                                                (same relative paths; put OUTDIR first on the include path)
Layout reference: i386 with -malign-double, the decomp's PS2-layout host build.
"""
import argparse, shutil, collections, os, pathlib, re, sys

FLAGS = ["-x", "c", "-std=gnu89", "-target", "i386-unknown-linux-gnu", "-malign-double", "-w", "-fno-builtin",
         "-Iinclude", "-Iport/include", "-include", "port_libm.h", "-include", "port_compat.h"]


def load_clang():
    import clang.cindex as ci
    lib = os.environ.get("BT3_LIBCLANG")
    if lib:
        ci.Config.set_library_file(lib)
        ci.Config.set_compatibility_check(False)
    return ci


def units_of(ci, cursor, root):
    """Yield (file, struct_name, unit_bits, unit_start_bit, [fields]) for every bitfield storage unit of a record."""
    fields = [f for f in cursor.get_children() if f.kind == ci.CursorKind.FIELD_DECL]
    groups, cur = [], []
    for f in fields:
        if f.is_bitfield():
            cur.append(f)
        elif cur:
            groups.append(cur); cur = []
    if cur:
        groups.append(cur)
    name = cursor.spelling or cursor.type.spelling
    for g in groups:
        by_unit = collections.OrderedDict()
        for f in g:
            size = f.type.get_canonical().get_size() * 8
            off = cursor.type.get_offset(f.spelling) if f.spelling else None
            if off is None or off < 0:
                raise SystemExit(f"cannot get the offset of {name}.{f.spelling}")
            key = (size, off // size)
            by_unit.setdefault(key, []).append((f, off - (off // size) * size))
        for (size, idx), members in by_unit.items():
            yield (pathlib.Path(str(g[0].location.file)).resolve().relative_to(root).as_posix(), name, size, idx * size,
                   members)


def scan(root, sources, ci):
    index = ci.Index.create()
    seen = {}
    for src in sources:
        tu = index.parse(str(src), args=FLAGS, options=ci.TranslationUnit.PARSE_SKIP_FUNCTION_BODIES)
        for c in tu.cursor.walk_preorder():
            if c.kind not in (ci.CursorKind.STRUCT_DECL, ci.CursorKind.UNION_DECL) or not c.is_definition():
                continue
            if c.location.file is None:
                continue
            path = pathlib.Path(str(c.location.file)).resolve()
            try:
                path.relative_to(root)
            except ValueError:
                continue
            key = (str(path), c.extent.start.offset)
            if key in seen:
                continue
            us = list(units_of(ci, c, root))
            if us:
                seen[key] = (c, us)
    return seen


class Pad:
    """An anonymous padding member (same interface as a clang field cursor, as far as rewrite_unit needs)."""
    spelling = ""
    def __init__(self, width):
        self.width = width
    def get_bitfield_width(self):
        return self.width


TEXTS = {}  # path -> text of every game source and header


def referenced(record, field):
    """Is `field` used as .field / ->field in a file that mentions the record's type name?"""
    pat = re.compile(r"(?:[.]|->)\s*" + re.escape(field) + r"\b")
    users = [t for t in TEXTS.values() if re.search(r"\b" + re.escape(record) + r"\b", t)] if record else TEXTS.values()
    return any(pat.search(t) for t in users)


def decl(type_spelling, name, width):
    return f"{type_spelling} {name} : {width};" if name else f"{type_spelling} : {width};"


def rewrite_unit(size, members, base_type, force=None, record=""):
    """Declarations (big-endian order) for one unit whose members are (cursor, LE bit offset in unit)."""
    if size == 64:
        lo = [(f, o) for f, o in members if o + f.get_bitfield_width() <= 32]
        hi = [(f, o - 32) for f, o in members if o >= 32]
        t32 = "s32" if base_type.startswith(("s64", "long long", "signed")) else "u32"
        for f, o in members:
            if o < 32 < o + f.get_bitfield_width():
                # only an unreferenced field (padding) may cross bit 32: it becomes two anonymous paddings
                if referenced(record, f.spelling):
                    raise SystemExit(f"64-bit bitfield unit with a used field across bit 32: {f.spelling}")
                lo.append((Pad(32 - o), o))
                hi.append((Pad(o + f.get_bitfield_width() - 32), 0))
        out = []
        for half in (lo, hi):
            out += rewrite_unit(32, half, t32, force=t32) if half else [decl(t32, None, 32)]
        return out
    out, top = [], size
    for f, o in sorted(members, key=lambda m: -m[1]):
        end = o + f.get_bitfield_width()
        if top > end:
            out.append(decl(base_type, None, top - end))
        out.append(decl(force or (f.type.spelling if f.spelling else base_type), f.spelling or None, f.get_bitfield_width()))
        top = o
    if top > 0:
        out.append(decl(base_type, None, top))
    return out


def layout(ci, root, sources, flags, remap=lambda p: p):
    """{(record name, field): (abs bit offset, width, declared bits)} and {record: size} for every bitfield record."""
    index = ci.Index.create()
    fields, sizes = {}, {}
    for src in sources:
        tu = index.parse(str(remap(src)), args=flags, options=ci.TranslationUnit.PARSE_SKIP_FUNCTION_BODIES)
        for c in tu.cursor.walk_preorder():
            if c.kind not in (ci.CursorKind.STRUCT_DECL, ci.CursorKind.UNION_DECL) or not c.is_definition():
                continue
            fs = [f for f in c.get_children() if f.kind == ci.CursorKind.FIELD_DECL]
            if not any(f.is_bitfield() for f in fs):
                continue
            name = c.spelling or c.type.spelling
            if "anonymous" in name or "unnamed" in name:
                name = f"{pathlib.Path(str(c.location.file)).name}:{{{','.join(sorted(f.spelling for f in fs if f.spelling))}}}"
            sizes[name] = c.type.get_size()
            for f in fs:
                if f.is_bitfield() and f.spelling:
                    fields[(name, f.spelling)] = (c.type.get_offset(f.spelling), f.get_bitfield_width(),
                                                  f.type.get_canonical().get_size() * 8)
    return fields, sizes


def verify(root, sources, ci, out):
    le, le_sizes = layout(ci, root, sources, FLAGS)
    def remap(p):
        p = pathlib.Path(p)
        return out / mirror_rel(root, p)
    be_flags = ["-I" + str(out / "include")] + [f for f in FLAGS if f not in ("-malign-double",)]
    be_flags[be_flags.index("i386-unknown-linux-gnu")] = "powerpc-unknown-linux-gnu"
    be, be_sizes = layout(ci, root, sources, be_flags, remap)
    bad = 0
    for key, (off, w, _) in sorted(le.items()):
        if key not in be:
            if not referenced(key[0], key[1]):
                continue  # an unused field split into anonymous padding (rewrite_unit)
            print("missing in BE build:", key); bad += 1; continue
        boff, bw, U = be[key]
        unit = boff // U * U
        equiv = unit + (U - (boff - unit) - bw)
        if bw != w or equiv != off:
            print(f"MISMATCH {key}: LE bit {off} w{w}, BE {boff} w{bw} unit{U} -> LE-equivalent {equiv}"); bad += 1
    for name, size in le_sizes.items():
        if be_sizes.get(name) != size:
            print(f"SIZE {name}: {size} vs {be_sizes.get(name)}"); bad += 1
    print(f"verify: {len(le)} bitfields in {len(le_sizes)} records, {bad} problems")
    return 1 if bad else 0


def mirror_rel(root, p):
    """Where a scanned file lies in the mirror: its place under the decomp, a prepared source at its original's."""
    gen = root / "port/build/gen/src"
    return p.relative_to(gen) if str(p).startswith(str(gen) + "/") else p.relative_to(root)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--decomp", default=os.environ.get("WPL_BT4_BUILD", str(pathlib.Path.home() / ".cache/wpl/bt4")))
    ap.add_argument("cmd", choices=("scan", "rewrite", "verify"))
    ap.add_argument("outdir", nargs="?")
    a = ap.parse_args()
    root = pathlib.Path(a.decomp).resolve()
    os.chdir(root)
    sys.path.insert(0, str(root / "port/tools"))
    import portsrc
    ci = load_clang()
    sources = [portsrc.prepare(f)[0] for f in portsrc.sources()]
    for p in list(sources) + sorted((root / "include").rglob("*.h")):
        TEXTS[str(p)] = p.read_text(encoding="latin-1")
    for p in list(sources) + sorted((root / "include").rglob("*.h")):
        TEXTS[str(p)] = p.read_text(encoding="latin-1")
    if a.cmd == "verify":
        return verify(root, sources, ci, pathlib.Path(a.outdir).resolve())
    found = scan(root, sources, ci)
    edits = collections.defaultdict(list)  # file -> [(start, end, text)]
    n_units = 0
    for (path, _), (c, us) in sorted(found.items()):
        for rel, name, size, start, members in us:
            n_units += 1
            fields = [f for f, _ in members]
            base = fields[0].type.spelling
            layout = " ".join(f"{f.spelling or '<pad>'}@{o}:{f.get_bitfield_width()}" for f, o in members)
            if a.cmd == "scan":
                print(f"{rel}: {name} u{size}@{start // 8}: {layout}")
                continue
            text = pathlib.Path(path).read_bytes()
            s = min(f.extent.start.offset for f in fields)
            e = max(f.extent.end.offset for f in fields)
            semi = text.index(b";", e)
            if text[e:semi].strip():
                raise SystemExit(f"{rel}: {name}: unexpected text after the last field: {text[e:semi]!r}")
            body = text[s:semi + 1].decode("latin-1")
            # every field of the unit must be its own declaration inside [s, semi]
            code = re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", body, flags=re.S))
            if code.count(";") != len(fields):
                raise SystemExit(f"{rel}: {name}: the unit's span holds other declarations ({code.count(';')} vs {len(fields)} fields): {body!r}")
            edits[path].append((s, semi + 1, " ".join(rewrite_unit(size, members, base, record=name))))
    if a.cmd == "scan":
        print(f"{n_units} bitfield units in {len({k[0] for k in found})} records")
        return 0
    out = pathlib.Path(a.outdir).resolve()
    # The output is a full mirror of include/ and src/: a header that is not rewritten but includes a rewritten one
    # with quotes would otherwise find the original next to itself. A game source that portsrc.py prepares (C for
    # INCLUDE_ASM functions) is mirrored as prepared, at the original's place. Compile from the mirror only.
    for top in ("include", "src"):
        shutil.copytree(root / top, out / top, dirs_exist_ok=True)
    for f in portsrc.sources():
        prepared = portsrc.prepare(f)[0]
        if pathlib.Path(prepared) != f:
            shutil.copyfile(prepared, out / f.relative_to(root))
    for path, es in edits.items():
        text = pathlib.Path(path).read_bytes().decode("latin-1")
        for s, e, new in sorted(es, reverse=True):
            text = text[:s] + "/* wpl bitfields_le */ " + new + text[e:]
        rel = mirror_rel(root, pathlib.Path(path))
        (out / rel).write_text(text, encoding="latin-1")
        print(f"rewrote {len(es)} unit(s) in {rel}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
