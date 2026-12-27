"""A small timing model of the Cortex-M7: cycles for a straight run of instructions. In order, two
at a time, one floating-point operation and one memory access per cycle, results after a few cycles.
The figures are common knowledge about the core, not from ARM; tools/m7bench.py scales the total to
what a Bento measured."""
import re, subprocess

LAT = {"vadd": 3, "vsub": 3, "vmul": 3, "vnmul": 3, "vfma": 5, "vfms": 5, "vfnma": 5, "vfnms": 5, "vmla": 5, "vmls": 5,
       "vcvt": 3, "vcvtb": 3, "vcvtt": 3, "vcmp": 2, "vcmpe": 2, "vmrs": 2, "vneg": 1, "vabs": 1, "vsel": 1, "vdiv": 16, "vsqrt": 14,
       "vldr": 3, "vldmia": 3, "ldr": 2, "ldrb": 2, "ldrh": 2, "ldrsh": 2, "ldrsb": 2, "ldrd": 2, "mul": 2, "mla": 2, "sdiv": 8, "udiv": 8}

def regs(text):
    out = []
    for a, b in re.findall(r"\b([rs]\d+|sp|lr|ip|fp|sl|sb|pc)\b(?:-([rs]\d+))?", text):
        if b: out += [a[0] + str(i) for i in range(int(a[1:]), int(b[1:]) + 1)]
        else: out.append(a)
    return out

def decode(line):
    m = re.match(r"\s*([0-9a-f]+):\t([^\t]+)(?:\t(.*))?$", line)
    if not m or m[2][0] == ".": return None
    addr, op, args = int(m[1], 16), m[2].split(".")[0].strip(), re.split(r"\s[@;<]", (m[3] or ""))[0]
    if op.startswith("vsel"): op = "vsel"
    first, _, rest = args.partition(",")
    dst, src = regs(first), regs(rest)
    kind = "fp" if op[0] == "v" and op not in ("vldr", "vstr", "vldmia", "vstmia", "vpush", "vpop", "vmov") else "int"
    n = 1
    if op in ("vstr", "str", "strb", "strh", "strd", "cmp", "cmn", "tst", "vcmp", "vcmpe", "teq", "cbz", "cbnz"): src += dst; dst = ["flags"] if op[0] in "ct" or op[:4] == "vcmp" else []
    if op.startswith(("vldm", "ldmia", "pop", "vpop")): src, dst = (dst if "{" in rest else ["sp"]), regs(rest if "{" in rest else args); n = len(dst)
    if op.startswith(("vstm", "stm", "push", "vpush")): src, dst = regs(args), []; n = max(1, len(src) - 1)
    if op.startswith(("vfma", "vfms", "vfnm", "vmla", "vmls", "vcvtt", "mla", "bfi")): src += dst
    if op == "vmrs": src, dst = ["flags"], ["flags"]
    if op.startswith("vsel") or re.match(r"(b|it|mov|add|sub|or|and|vmov)(eq|ne|gt|ge|lt|le|mi|pl|cs|cc|hi|ls)", op): src.append("flags")
    mem = op.startswith(("ldr", "str", "vldr", "vstr", "vldm", "vstm", "ldm", "stm", "push", "pop", "vpush", "vpop"))
    return addr, (op, dst, src, kind, mem, n)

class Timing:
    def __init__(self, elf, objdump="arm-none-eabi-objdump"):
        text = subprocess.run([objdump, "-d", "--no-show-raw-insn", elf], check=True, capture_output=True, text=True).stdout
        self.code = dict(filter(None, map(decode, text.splitlines())))
    def cycles(self, addr, size):
        ready, t, slots, fp, mem, last = {}, 0, 0, 0, 0, 0
        for a in range(addr, addr + size, 2):
            if a not in self.code: continue
            op, dst, src, kind, is_mem, n = self.code[a]
            at = max([t] + [ready.get(r, 0) for r in src])
            if kind == "fp": at = max(at, fp)
            if is_mem: at = max(at, mem)
            if at == t and slots == 2: at += 1
            if at > t: t, slots = at, 0
            slots += 1
            lat = LAT.get(op, 1)
            for r in dst: ready[r] = t + lat
            if kind == "fp": fp = t + (lat if op in ("vdiv", "vsqrt") else 1)
            if is_mem: mem = t + n
            if op[0] == "b" and op[:3] not in ("bic", "bfi") or op in ("cbz", "cbnz"): t += 1; slots = 0
        return t + (1 if slots else 0)
