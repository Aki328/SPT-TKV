"""Read IL2CPP global-metadata.dat (v31) and dump a named type's fields/methods.

The local GameDump builds carry GameAssembly.dll/.pdb but no dump.cs, so this is
the offline oracle for "what does this class actually declare on THIS build".
Names, arities and parameter names come straight from the metadata tables; no
RVA or offset is inferred, and nothing here is a substitute for
tools/verify/verify_manifest.py.

`typeIndex` is printed raw and is NOT decoded: it indexes the Il2CppType table
in the generated Il2CppMetadataRegistration inside GameAssembly.dll, which
global-metadata.dat does not carry. Field/parameter TYPES therefore need the
binary or a runtime read; only the names are available here.

Usage:
    python tools/il2cpp_metadata.py <global-metadata.dat> <TypeName> [more...]
    python tools/il2cpp_metadata.py <global-metadata.dat> --search <substring>
"""

import argparse
import struct
import sys

HEADER_PAIRS = 31
TYPEDEF_SIZE = 88
METHOD_SIZE = 36
FIELD_SIZE = 12
PARAM_SIZE = 12
PROPERTY_SIZE = 20

# Il2CppTypeDefinition, unpacked as 16 int32 + 8 uint16 + 2 uint32.
TD_NAME, TD_NAMESPACE, TD_BYVAL, TD_DECLARING, TD_PARENT = 0, 1, 2, 3, 4
TD_FIELD_START, TD_METHOD_START, TD_EVENT_START, TD_PROPERTY_START = 8, 9, 10, 11
TD_METHOD_COUNT, TD_PROPERTY_COUNT, TD_FIELD_COUNT = 16, 17, 18


class Metadata:
    def __init__(self, path):
        with open(path, "rb") as fh:
            self.data = fh.read()
        sig, ver = struct.unpack_from("<Ii", self.data, 0)
        if sig != 0xFAB11BAF:
            raise SystemExit("not global-metadata.dat (signature %08X)" % sig)
        if ver != 31:
            raise SystemExit("unsupported metadata version %d (this reader is v31)" % ver)
        self.h = [struct.unpack_from("<ii", self.data, 8 + i * 8) for i in range(HEADER_PAIRS)]
        self.string_off = self.h[2][0]
        self.td_off, td_size = self.h[19]
        self.types = [
            struct.unpack_from("<16i8HI2i", self.data, self.td_off + k * TYPEDEF_SIZE)
            for k in range(td_size // TYPEDEF_SIZE)
        ]
        self._by_name = {}
        for i, t in enumerate(self.types):
            self._by_name.setdefault(self.str(t[TD_NAME]), []).append(i)

    def str(self, index):
        if index < 0:
            return ""
        end = self.data.index(b"\0", self.string_off + index)
        return self.data[self.string_off + index:end].decode("utf-8", "replace")

    def find(self, name):
        return self._by_name.get(name, [])

    def search(self, needle):
        low = needle.lower()
        return [i for i, t in enumerate(self.types) if low in self.str(t[TD_NAME]).lower()]

    def qualified(self, i):
        t = self.types[i]
        ns = self.str(t[TD_NAMESPACE])
        name = self.str(t[TD_NAME])
        return "%s.%s" % (ns, name) if ns else name

    def fields(self, i):
        t = self.types[i]
        start, count = t[TD_FIELD_START], t[TD_FIELD_COUNT]
        off, _ = self.h[11]
        out = []
        for k in range(count):
            name_idx, type_idx, token = struct.unpack_from("<iiI", self.data, off + (start + k) * FIELD_SIZE)
            out.append((self.str(name_idx), type_idx, token))
        return out

    def params(self, start, count):
        off, _ = self.h[10]
        out = []
        for k in range(count):
            name_idx, token, type_idx = struct.unpack_from("<iIi", self.data, off + (start + k) * PARAM_SIZE)
            out.append((self.str(name_idx), type_idx))
        return out

    def methods(self, i):
        t = self.types[i]
        start, count = t[TD_METHOD_START], t[TD_METHOD_COUNT]
        off, _ = self.h[5]
        out = []
        for k in range(count):
            v = struct.unpack_from("<9i", self.data, off + (start + k) * METHOD_SIZE)
            # nameIndex, declaringType, returnType, <const 0x08000000>,
            # parameterStart, genericContainerIndex, token,
            # flags|iflags<<16, slot|parameterCount<<16
            out.append({
                "name": self.str(v[0]),
                "return_type": v[2],
                "params": self.params(v[4], v[8] >> 16),
                "flags": v[7] & 0xFFFF,
                "slot": v[8] & 0xFFFF,
            })
        return out

    def properties(self, i):
        t = self.types[i]
        start, count = t[TD_PROPERTY_START], t[TD_PROPERTY_COUNT]
        off, _ = self.h[4]
        out = []
        for k in range(count):
            name_idx, get, set_, attrs, token = struct.unpack_from(
                "<iiiII", self.data, off + (start + k) * PROPERTY_SIZE)
            out.append(self.str(name_idx))
        return out

    def parent(self, i):
        # parentIndex is an encoded TypeIndex, not a typedef index; it cannot be
        # resolved without the binary's Il2CppType table.
        return self.types[i][TD_PARENT]


def dump(md, i):
    print("=" * 78)
    print("%s   [typedef %d]" % (md.qualified(i), i))
    props = md.properties(i)
    if props:
        print("  properties (%d): %s" % (len(props), ", ".join(props)))
    fields = md.fields(i)
    print("  fields (%d):" % len(fields))
    for name, type_idx, token in fields:
        print("    %-46s typeIndex=%-8d token=0x%08X" % (name, type_idx, token))
    methods = md.methods(i)
    print("  methods (%d):" % len(methods))
    for m in methods:
        args = ", ".join(n or "?" for n, _ in m["params"])
        print("    %s(%s)" % (m["name"], args))


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("metadata")
    ap.add_argument("names", nargs="*")
    ap.add_argument("--search", help="list types whose name contains this substring")
    args = ap.parse_args()

    md = Metadata(args.metadata)
    if args.search:
        hits = md.search(args.search)
        print("%d type(s) matching %r" % (len(hits), args.search))
        for i in hits:
            print("  %s" % md.qualified(i))
        return 0
    if not args.names:
        ap.error("give at least one type name, or --search")
    missing = []
    for name in args.names:
        hits = md.find(name)
        if not hits:
            missing.append(name)
            continue
        for i in hits:
            dump(md, i)
    if missing:
        print("NOT FOUND: %s" % ", ".join(missing), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())