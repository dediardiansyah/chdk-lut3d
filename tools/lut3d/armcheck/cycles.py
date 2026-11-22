"""Rough ARM946E-S cycle count for armcheck.py --cycles (needs capstone).

ARM9E-S pipeline rules, caches assumed to hit: 1 cycle per instruction,
+2 for a taken branch or any other change of flow, LDM/STM one cycle per
register, MUL/MLA 2 cycles, +1 for a shift by register, and interlocks when
an instruction reads the result of the one before: LDR +1, LDRB/LDRH/LDRSH
+2 (+1 one instruction later), MUL/SMULxy family +1. Good for comparing
versions of the same code, not for absolute times: on the camera cache
misses and memory waits come on top."""
import bisect
from collections import defaultdict

import capstone
from capstone import arm

WORD_LOADS = {arm.ARM_INS_LDR}
HALF_LOADS = {arm.ARM_INS_LDRH, arm.ARM_INS_LDRSH, arm.ARM_INS_LDRB, arm.ARM_INS_LDRSB}
MULTI = {arm.ARM_INS_LDM, arm.ARM_INS_POP, arm.ARM_INS_STM, arm.ARM_INS_PUSH,
         arm.ARM_INS_LDMDA, arm.ARM_INS_LDMDB, arm.ARM_INS_LDMIB, arm.ARM_INS_STMDA, arm.ARM_INS_STMDB,
         arm.ARM_INS_STMIB}
MULS = {arm.ARM_INS_MUL, arm.ARM_INS_MLA}
DSP_MULS = {arm.ARM_INS_SMULBB, arm.ARM_INS_SMULBT, arm.ARM_INS_SMULTB, arm.ARM_INS_SMULTT,
            arm.ARM_INS_SMLABB, arm.ARM_INS_SMLABT, arm.ARM_INS_SMLATB, arm.ARM_INS_SMLATT}


class Counter:
    def __init__(self, code, base, symbols):
        self.code, self.base = code, base
        self.md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
        self.md.detail = True
        self.syms = sorted(symbols)                  # (address, name)
        self.addrs = [a for a, _ in self.syms]
        self.cache = {}
        self.cycles = defaultdict(int)
        self.per_addr = defaultdict(int)
        self.prev = self.prev2 = None

    def info(self, addr):
        i = self.cache.get(addr)
        if i is None:
            ins = next(self.md.disasm(self.code[addr - self.base:addr - self.base + 4], addr))
            reads, writes = ins.regs_access()
            extra, load, lat = 0, None, set()
            if ins.id in MULTI:
                n = sum(1 for op in ins.operands if op.type == arm.ARM_OP_REG) - (ins.id in (arm.ARM_INS_LDM, arm.ARM_INS_STM, arm.ARM_INS_LDMDA, arm.ARM_INS_LDMDB, arm.ARM_INS_LDMIB, arm.ARM_INS_STMDA, arm.ARM_INS_STMDB, arm.ARM_INS_STMIB))
                extra = max(n, 1) - 1
                if ins.id in (arm.ARM_INS_LDM, arm.ARM_INS_POP, arm.ARM_INS_LDMIB, arm.ARM_INS_LDMDA, arm.ARM_INS_LDMDB):
                    load, lat = 'word', {ins.operands[-1].reg}
            elif ins.id in WORD_LOADS:
                load, lat = 'word', {ins.operands[0].reg}
            elif ins.id in HALF_LOADS:
                load, lat = 'half', {ins.operands[0].reg}
            elif ins.id in MULS:
                extra, load, lat = 1, 'mul', {ins.operands[0].reg}
            elif ins.id in DSP_MULS:
                load, lat = 'mul', {ins.operands[0].reg}
            if any(op.type == arm.ARM_OP_REG and op.shift.type in (arm.ARM_SFT_ASR_REG, arm.ARM_SFT_LSL_REG,
                                                                   arm.ARM_SFT_LSR_REG, arm.ARM_SFT_ROR_REG)
                   for op in ins.operands):
                extra += 1
            i = (set(reads), extra, load, lat)
            self.cache[addr] = i
        return i

    def func(self, addr):
        k = bisect.bisect_right(self.addrs, addr) - 1
        return self.syms[k][1] if k >= 0 else '?'

    def hook(self, uc, addr, size, user):
        reads, extra, load, lat = self.info(addr)
        c = 1 + extra
        p, p2 = self.prev, self.prev2
        if p is not None and p[0] + 4 != addr:
            self.cycles[self.func(p[0])] += 2               # change of flow
            self.per_addr[p[0]] += 2
            p2 = None
        if p is not None and p[2] and reads & p[3]:
            c += 2 if p[2] == 'half' else 1
        elif p2 is not None and p2[2] == 'half' and reads & p2[3]:
            c += 1
        self.cycles[self.func(addr)] += c
        self.per_addr[addr] += c
        self.prev2, self.prev = p, (addr, reads, load, lat)


def count(emulator_fn, run_fn, code, base, symbols, addr, rtb, strip):
    """cycles per function for one run of the strip; returns (dict, blocks, Counter)"""
    from unicorn import UC_HOOK_CODE
    cnt = Counter(code, base, symbols)
    mu = emulator_fn(code)
    mu.hook_add(UC_HOOK_CODE, cnt.hook)
    _, blocks = run_fn(mu, addr, rtb, strip)
    return dict(cnt.cycles), blocks, cnt


def listing(cnt, func, blocks):
    """the instructions of one function with their cycles per block"""
    lines = []
    for a in sorted(x for x in cnt.per_addr if cnt.func(x) == func):
        ins = next(cnt.md.disasm(cnt.code[a - cnt.base:a - cnt.base + 4], a))
        lines.append('  %06x %6.2f  %s %s' % (a, cnt.per_addr[a] / blocks, ins.mnemonic, ins.op_str))
    return lines
