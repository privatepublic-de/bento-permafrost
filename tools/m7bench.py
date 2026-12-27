#!/usr/bin/env python3
"""Runs the engine on an emulated Cortex-M7 (needs unicorn: `make venv`).

1. Counts instructions per 128-frame block over 4 s of stress input (test/m7.c). Instructions, not
   cycles: the M7 can pair some of them, but cache misses and memory waits come on top. The true
   load is on the Bento: Project menu > Plugins > Developer.
2. Counts data-cache misses in the 64 KB buffer, which is slow SDRAM: 16 KB, 4 ways, 32-byte lines,
   emptied before every block, as the rest of the firmware uses it too. An estimate, with an
   assumed price per miss.
3. Checks that the ARM build makes the same sound as the desktop build."""
import array, math, os, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from m7time import Timing
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_BLOCK, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MEM_WRITE
from unicorn.arm_const import *
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GCC = os.environ.get("ARM_GCC", "arm-none-eabi-gcc")
FLAGS = "-mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard -O2 -std=gnu99 -fno-math-errno -ffreestanding".split()
BUDGET = 64000   # cycles per block: 5% of 480 MHz (SDK guide, section 5)
STOP, BLOCKS = 0x00F00000, 1500
SILENT = "-DSILENT=1" in sys.argv
CACHED = range(0, 320) if SILENT else range(400, 720)   # blocks to model
# Fitted to a Bento (firmware 1.7.7), for the four blocks that got each version turned off:
#   0.1.1, silent       measured 5.7 5.5 5.2 6.7 %, this model 5.4 5.6 5.6 6.5
#   0.1.2, quiet sound  measured 5.2 6.3 5.6 5.0 %, this model 5.0 6.6 5.8 5.6
# What m7time.py says is multiplied by CPI; MISS is cycles per 32 bytes from the buffer (half as much
# again if they were changed).
CPI, MISS = 1.3, 230

def main(defs):
    src = os.path.join(ROOT, "test/m7.c")
    with tempfile.TemporaryDirectory() as tmp:
        elf, bin_, host = (os.path.join(tmp, f) for f in ("m7.elf", "m7.bin", "host"))
        subprocess.run([GCC, *FLAGS, *defs, src, "-nostdlib", "-Wl,-Ttext=0x10000,-e,m7_init", "-lgcc", "-o", elf], check=True)
        nm = subprocess.run([GCC.replace("gcc", "nm"), elf], check=True, capture_output=True, text=True).stdout
        subprocess.run([GCC.replace("gcc", "objcopy"), "-O", "binary", elf, bin_], check=True)
        subprocess.run(["cc", "-O2", "-w", *defs, src, "-o", host], check=True)
        want = array.array("f", subprocess.run([host, str(BLOCKS)], check=True, capture_output=True).stdout)
        image = open(bin_, "rb").read()
        timing = Timing(elf, GCC.replace("gcc", "objdump"))
    sym = {l.split()[2]: int(l.split()[0], 16) for l in nm.splitlines() if len(l.split()) == 3}
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M7)
    uc.mem_map(0, 0x1000000); uc.mem_write(0x10000, image)
    uc.reg_write(UC_ARM_REG_FPEXC, 0x40000000)
    n, size_of = [0], {}
    def block(uc, addr, size, _):
        k = size_of.get((addr, size))
        if k is None: k = size_of[addr, size] = timing.cycles(addr, size)
        n[0] += k
    uc.hook_add(UC_HOOK_BLOCK, block)
    def call(name):
        n[0] = 0
        uc.reg_write(UC_ARM_REG_SP, 0xE00000); uc.reg_write(UC_ARM_REG_LR, STOP | 1)
        uc.emu_start(sym[name] | 1, STOP)
        return n[0]
    sets, dirty, misses, base = [[] for _ in range(128)], set(), [0], sym["sdram"]
    def access(uc, kind, addr, size, value, _):
        if not base <= addr < base + 65536: return
        line = addr >> 5; ways = sets[line & 127]
        if ways and ways[-1] == line:
            if kind == UC_MEM_WRITE: dirty.add(line)
            return
        if line in ways: ways.remove(line)
        else:
            misses[0] += 1
            if len(ways) == 4 and ways.pop(0) in dirty: misses[0] += 0.5   # has to be written back
            dirty.discard(line)
        ways.append(line)
        if kind == UC_MEM_WRITE: dirty.add(line)
    call("m7_init")
    cost, got = [], array.array("f")
    slow, hook, during = [], None, []
    for k in range(BLOCKS):
        if k == CACHED.start: hook = uc.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, access); uc.ctl_flush_tb()   # or old code runs on unseen
        if k == CACHED.stop: uc.hook_del(hook); uc.ctl_flush_tb()
        call("m7_block"); misses[0] = 0
        for s in sets: s.clear()
        dirty.clear()
        call("m7_task"); during.append(uc.reg_read(UC_ARM_REG_R0)); misses[0] = 0
        cost.append(call("m7_process"))
        if k in CACHED: slow.append((cost[-1], misses[0]))
        for ch in ("il", "ir"): got.frombytes(bytes(uc.mem_read(sym[ch], 512)))
    cost = cost[200:]; mean, peak = sum(cost) / len(cost), max(cost)
    print(f"cycles in the core per block: mean {mean:.0f} ({100 * mean / BUDGET:.0f}% of {BUDGET}), 99% below {sorted(cost)[len(cost) * 99 // 100]}, peak {peak} ({100 * peak / BUDGET:.0f}%)")
    print(f"cache misses per block: mean {sum(s for _, s in slow) / len(slow):.0f}, peak {max(s for _, s in slow)}")
    est = [CPI * c + MISS * s for c, s in slow]
    run4 = max(min(est[i:i + 4]) for i in range(len(est) - 3))
    print(f"estimated load: mean {sum(est) / len(est) / BUDGET:.0%}, peak {max(est) / BUDGET:.0%}, worst four in a row all above {run4 / BUDGET:.0%} (the Bento stops a plugin at 100%)")
    names = "LOAD FWD STORE ENERGY PLAN SYN OUT IDLE".split()
    first = during[CACHED.start:CACHED.stop]   # BY TASK
    print("load of a block by the task it starts in, mean/peak %:", ", ".join(f"{names[t]} {100 * sum(v) / len(v) / BUDGET:.0f}/{100 * max(v) / BUDGET:.0f}"
          for t in range(len(names)) for v in [[x for x, u in zip(est, first) if u == t]] if v))
    hook = uc.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, access); uc.ctl_flush_tb(); rows = {}
    for _ in range(3):
        call("m7_block"); call("m7_hop")
        while True:
            call("m7_task"); t = uc.reg_read(UC_ARM_REG_R0); misses[0] = 0
            if names[t] == "IDLE": break
            k = call("m7_step"); r = rows.setdefault(t, [0, 0, 0, 0])
            for i, x in enumerate((1, k, misses[0], uc.reg_read(UC_ARM_REG_R0))): r[i] += x
    print("per hop      steps  core cycles misses  claimed  claimed / estimated")
    for t in sorted(rows) + ["all"]:
        r = [x / 3 for x in (rows[t] if t != "all" else map(sum, zip(*rows.values())))]
        print(f"  {names[t] if t != 'all' else t:8s} {r[0]:7.0f} {r[1]:11.0f} {r[2]:7.0f} {r[3]:9.0f}  {r[3] / (CPI * r[1] + MISS * r[2]):.2f}")
    err = sum((a - b) ** 2 for a, b in zip(got, want)); sig = sum(b * b for b in want)
    snr = 10 * math.log10((sig + 1e-30) / (err + 1e-30))
    print(f"{'ok  ' if snr > 40 or SILENT else 'FAIL'} ARM and desktop builds sound the same (error {-snr:.0f} dB)")
    return snr <= 40 and not SILENT
sys.exit(main(sys.argv[1:]))
