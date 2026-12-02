# ABOUTME: Re-emits PS2Recomp's translation of the hierarchy walk functions with the guest registers in a local struct (host registers),
# ABOUTME: the same per-instruction code otherwise; the runtime registers them over the originals (native/runtime/wotm_hierfast.inc).
"""usage: python3 tools/hiernative.py <recomp dir> <out .inc> [function ...]

<recomp dir> holds PS2Recomp's output (recomp/retail: one <symbol>_0x<address>.cpp per function, game code, not in the repo).
Each listed function (default: the hierarchy walk set below) is copied with these changes only:
  - `ctx->field` and the register macros' `ctx` argument name a local struct (WotmHnRegs) loaded from the context at entry,
    so the compiler keeps the CPU and FPU registers in host registers instead of reading and writing the context in memory;
    the VU0 registers stay in the context, where the VU0 microprograms (vcallms) read and write them;
  - every way out of the function (return, a call into other guest code, a scheduler checkpoint, an exception) first stores
    the registers the function uses back into the context, and a call reloads them after it returns.
Memory accesses, arithmetic, branches and calls are PS2Recomp's text unchanged, so every instruction does what it did; only where
the registers live while the function runs changes. Registers the function never names stay in the context untouched.
Exit status 1 when a listed function is missing or its text has a construct this tool doesn't know (it never guesses).
"""
import os
import re
import sys

DEFAULT_FUNCTIONS = ["hierTraverseAsm", "hierCsUpdateAsm", "pktAddVu1ObjAsm", "hierTraceCsList__Fi"]

SIGNATURE = re.compile(r"^void (\w+)\(uint8_t\* rdram, R5900Context\* ctx, PS2Runtime \*runtime\) \{$")
DISPATCH = re.compile(r'runtime->dispatchGuestBranch\(rdram, ctx, ([^;]*?"[^"]*")\)')
CHECKPOINT = re.compile(r"runtime->eeCheckpointDue\(\)")
EXCEPTION = re.compile(r"runtime->SignalException\(ctx, (\w+)\);")
KNOWN_RUNTIME = ("runtime->Load", "runtime->Store", "runtime->SignalException", "runtime->executeVU0Microprogram")

GPR_USE = re.compile(r"\b(?:SET_)?GPR_\w+\(L, (\d+)\b")
ARRAY_USE = re.compile(r"\bL->(r|f)\[(\d+)\]")
SCALAR_USE = re.compile(r"\bL->(\w+)\b(?!\[)")
SCALARS = {"pc", "hi", "lo", "sa", "f_acc", "fcr31", "in_delay_slot", "branch_pc"}


def fail(msg):
    print(f"hiernative: {msg}", file=sys.stderr)
    sys.exit(1)


def find_source(recomp, name):
    hits = [f for f in os.listdir(recomp) if re.fullmatch(re.escape(name) + r"_0x[0-9a-f]+\.cpp", f)]
    if len(hits) != 1:
        fail(f"{name}: expected one {name}_0x<address>.cpp in {recomp}, found {len(hits)}")
    address = int(hits[0][len(name) + 3:-4], 16)
    return os.path.join(recomp, hits[0]), address


def body_of(path):
    with open(path, encoding="utf-8") as f:
        lines = f.read().split("\n")
    start = next((k for k, line in enumerate(lines) if SIGNATURE.match(line)), None)
    if start is None:
        fail(f"{path}: no recompiled function signature")
    end = max(k for k, line in enumerate(lines) if line == "}")
    if end <= start or any(SIGNATURE.match(line) for line in lines[start + 1:end]):
        fail(f"{path}: expected exactly one function")
    return lines[start + 1:end]


def rewrite(lines, path):
    out = []
    for line in lines:
        text = line
        if "runtime->" in text:
            text = DISPATCH.sub(r"wotmHnCall(rdram, @CTX@, runtime, *L, hnStore, hnLoad, \1)", text)
            text = CHECKPOINT.sub(r"wotmHnCheckpoint(@CTX@, runtime, *L)", text)
            text = EXCEPTION.sub(r"{ hnStore(*L, *@CTX@); runtime->SignalException(@CTX@, \1); hnLoad(*L, *@CTX@); }", text)
            for call in re.findall(r"runtime->\w+", text):
                if not call.startswith(KNOWN_RUNTIME):
                    fail(f"{path}: unknown runtime call {call} in: {line.strip()}")
        text = re.sub(r"\breturn;", "{ hnStore(*L, *@CTX@); return; }", text)
        text = text.replace("ctx->", "L->").replace("L->vu0_", "ctx->vu0_").replace("L->vi[", "ctx->vi[")
        text = re.sub(r"\(ctx, ", "(L, ", text)
        if re.search(r"\bctx\b", re.sub(r'"[^"]*"', "", text).replace(", ctx)", "").replace("ctx->vu0_", "").replace("ctx->vi[", "")):
            if not re.search(r"runtime->(Load|Store|executeVU0Microprogram)\w*\(rdram, ctx,", text):
                fail(f"{path}: a use of ctx this tool doesn't handle: {line.strip()}")
        out.append(text.replace("@CTX@", "ctx"))
    return out


def uses(lines):
    text = "\n".join(lines)
    gprs = {int(n) for n in GPR_USE.findall(text)}
    arrays = {"r": set(gprs), "f": set()}
    for field, n in ARRAY_USE.findall(text):
        arrays[field].add(int(n))
    arrays["r"].discard(0)
    scalars = set()
    for field in SCALAR_USE.findall(text):
        if field in arrays:
            continue
        if field not in SCALARS:
            fail(f"context field {field} not in this tool's list (add it to SCALARS and WotmHnRegs)")
        scalars.add(field)
    scalars.update({"pc", "in_delay_slot", "branch_pc"})
    return arrays, scalars


def copier(name, arrays, scalars):
    """Functions copying the used fields between the local registers (L) and the context (C), one per direction."""
    fields = []
    for field in ("r", "f"):
        fields += [f"{field}[{n}]" for n in sorted(arrays[field])]
    fields += sorted(scalars)
    load = "\n".join(f"        L.{f} = C.{f};" for f in fields)
    store = "\n".join(f"        C.{f} = L.{f};" for f in fields)
    return (f"    static PS2_FORCEINLINE void {name}Load(WotmHnRegs &L, const R5900Context &C)\n    {{\n{load}\n    }}\n"
            f"    static PS2_FORCEINLINE void {name}Store(const WotmHnRegs &L, R5900Context &C)\n    {{\n{store}\n    }}\n")


def emit(name, address, lines, path):
    body = rewrite(lines, path)
    arrays, scalars = uses(body)
    ns = f"hn_{name}"
    out = [f"// {name} (0x{address:x}), from {os.path.basename(path)}",
           f"namespace {ns}",
           "{",
           copier("hn", arrays, scalars).rstrip("\n"),
           "}",
           f"static void wotmHn_{name}(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)",
           "{",
           f"    using namespace {ns};",
           "    WotmHnRegs regs;",
           "    WotmHnRegs *const L = &regs;",
           "    hnLoad(regs, *ctx);"]
    out += body
    out += ["    hnStore(regs, *ctx);", "}", ""]
    return "\n".join(out)


def main():
    if len(sys.argv) < 3 or sys.argv[1] in ("-h", "--help"):
        print(__doc__)
        sys.exit(0 if len(sys.argv) > 1 and sys.argv[1] in ("-h", "--help") else 2)
    recomp, out_path = sys.argv[1], sys.argv[2]
    names = sys.argv[3:] or DEFAULT_FUNCTIONS
    parts = ["// Generated by tools/hiernative.py from PS2Recomp's output (game code). Do not edit; do not commit.", ""]
    table = []
    for name in names:
        path, address = find_source(recomp, name)
        parts.append(emit(name, address, body_of(path), path))
        table.append(f"    {{0x{address:x}u, &wotmHn_{name}, \"{name}\"}},")
    parts.append("static const WotmHnFunction kWotmHnFunctions[] = {")
    parts += table
    parts.append("};")
    parts.append("")
    text = "\n".join(parts)
    old = open(out_path, encoding="utf-8").read() if os.path.exists(out_path) else None
    if old != text:   # rewritten only when it changes, so the build doesn't recompile for nothing
        with open(out_path, "w", encoding="utf-8") as f:
            f.write(text)
    print(f"hiernative: {len(names)} functions -> {out_path}")


if __name__ == "__main__":
    main()
