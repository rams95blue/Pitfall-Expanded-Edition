# Import ptle-pc symbols into Ghidra (PITFALL_unpacked.exe).
# Script Manager -> run, pick symbols/ptle_pc_full.csv (then optionally ptle_pc_classes.csv).
#   - "Class::Method" names are created inside a class namespace
#   - source file + provenance + confidence go into the function's plate comment
#   - unnamed functions with a known source file get only the comment
#   - low-confidence names are prefixed with "maybe_"
# @category ptle-pc
# @runtime Jython

import csv
from ghidra.program.model.symbol import SourceType
from ghidra.app.util import NamespaceUtils

fm = currentProgram.getFunctionManager()
st = currentProgram.getSymbolTable()
listing = currentProgram.getListing()


def ns_for(path):
    return NamespaceUtils.createNamespaceHierarchy(path, None, currentProgram, SourceType.IMPORTED)


def apply_row(r):
    addr = toAddr(int(r["address"], 16))
    name = r["name"]
    func = fm.getFunctionAt(addr)
    if func is None and r.get("kind", "func") == "func" and (name or r.get("source_file")):
        func = createFunction(addr, None)
    if name:
        if r.get("confidence") == "low":
            name = "maybe_" + name
        parts = name.replace("~", "dtor_").split("::")
        ns = ns_for("::".join(parts[:-1])) if len(parts) > 1 else None
        if func is not None:
            func.setName(parts[-1], SourceType.IMPORTED)
            if ns is not None:
                func.setParentNamespace(ns)
        else:
            st.createLabel(addr, parts[-1], ns, SourceType.IMPORTED)
    if func is not None:
        bits = []
        if r.get("source_file"):
            bits.append("src: " + r["source_file"])
        bits.append("[%s, %s]" % (r.get("provenance", ""), r.get("confidence", "")))
        if r.get("xbox_addr"):
            bits.append("xbox debug: " + r["xbox_addr"])
        func.setComment("\n".join(bits))


path = askFile("ptle_pc_full.csv", "Import").getAbsolutePath()
n = 0
with open(path) as f:
    for r in csv.DictReader(f):
        try:
            apply_row(r)
            n += 1
        except Exception as e:  # keep going on odd rows
            print("skip %s: %s" % (r.get("address"), e))
print("ptle-pc: applied %d rows" % n)

if askYesOrNo("ptle-pc", "Also import vtables (ptle_pc_classes.csv)?"):
    cpath = askFile("ptle_pc_classes.csv", "Import").getAbsolutePath()
    with open(cpath) as f:
        for r in csv.DictReader(f):
            ns = ns_for(r["class"])
            st.createLabel(toAddr(int(r["vtable"], 16)), "vftable", ns, SourceType.IMPORTED)
    print("ptle-pc: vtables labelled")
