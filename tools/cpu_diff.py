#!/usr/bin/env python3
"""Differential CPU fuzzer: Taurus ARM926 core vs Unicorn (UC_CPU_ARM_926).

Generates random straight-line ARM / Thumb-1 programs (no control flow, loads/stores confined to a scratch
region), runs them through `taurus-cpu-test` and Unicorn, and compares registers, CPSR and scratch memory.

  .venv/bin/python tools/cpu_diff.py --arm 10000 --thumb 10000 [--seed N] [--exe build/tests/taurus-cpu-test]
"""
import argparse
import os
import random
import subprocess
import sys

sys.path[:] = [p for p in sys.path if os.path.abspath(p or '.') != os.path.dirname(os.path.abspath(__file__))]  # tools/dis.py shadows the stdlib

from unicorn import (Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_MODE_THUMB, UcError)
from unicorn.arm_const import *

try:
    from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM, CS_MODE_THUMB
except ImportError:  # pragma: no cover
    Cs = None

CODE_ADDR = 0x10000
SCR_ADDR = 0x100000
SCR_SIZE = 0x4000
MID = SCR_ADDR + 0x2000
M32 = 0xFFFFFFFF

UREGS = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5,
         UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11,
         UC_ARM_REG_R12, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC]

INTERESTING = [0, 1, 2, 3, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x10000, 0x7FFFFFFF, 0x80000000,
               0x80000001, 0xFFFFFFFE, 0xFFFFFFFF, 0x12345678, 0xDEADBEEF, 0x0000FFFF, 0xFFFF0000, 31, 32, 33, 64]


class Case:
    def __init__(self, thumb, code, regs, cpsr, scratch, count):
        self.thumb, self.code, self.regs, self.cpsr, self.scratch, self.count = thumb, code, regs, cpsr, scratch, count


# ------------------------------------------------------------------------------------------------
# ARM generator
# ------------------------------------------------------------------------------------------------
A_GPR = [0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 14]     # free registers
A_LIST = [0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 14]
A_PTR = [10, 11]
A_OFF = 9


def rv(rng):
    r = rng.random()
    if r < 0.4:
        return rng.choice(INTERESTING)
    if r < 0.6:
        return rng.getrandbits(8)
    return rng.getrandbits(32)


def acond(rng):
    return 0xE if rng.random() < 0.6 else rng.randrange(0, 15)


def a_dp(rng):
    c = acond(rng)
    opc = rng.randrange(16)
    cmp_ = 8 <= opc <= 11
    s = 1 if cmp_ else rng.getrandbits(1)
    rd = 0 if cmp_ else rng.choice(A_GPR)
    src = A_GPR + [15]
    rn = 0 if opc in (13, 15) else rng.choice(src)
    k = rng.random()
    if k >= 0.7 and rn == 15:   # QEMU reads PC as +8 with register-specified shifts; ARM ARM (and we) say +12
        rn = rng.choice(A_GPR)
    if k < 0.3:
        op2 = (1 << 25) | (rng.randrange(16) << 8) | rng.choice([rng.getrandbits(8), rng.getrandbits(8), 0xFF, 1, 0])
    elif k < 0.7:
        op2 = (rng.randrange(32) << 7) | (rng.randrange(4) << 5) | rng.choice(src)
    else:
        op2 = (rng.choice(A_GPR) << 8) | (rng.randrange(4) << 5) | 0x10 | rng.choice(A_GPR)
    return (c << 28) | (opc << 21) | (s << 20) | (rn << 16) | (rd << 12) | op2


def a_mul(rng):
    c = acond(rng)
    while True:
        rd, rm, rs, rn = (rng.choice(A_GPR) for _ in range(4))
        if rd != rm:
            break
    a = rng.getrandbits(1)
    s = rng.getrandbits(1)
    if not a:
        rn = 0
    return (c << 28) | (a << 21) | (s << 20) | (rd << 16) | (rn << 12) | (rs << 8) | 0x90 | rm


def a_mull(rng):
    c = acond(rng)
    while True:
        hi, lo, rm, rs = (rng.choice(A_GPR) for _ in range(4))
        if len({hi, lo, rm}) == 3:
            break
    u = rng.getrandbits(1)
    a = rng.getrandbits(1)
    s = rng.getrandbits(1)
    return (c << 28) | (1 << 23) | (u << 22) | (a << 21) | (s << 20) | (hi << 16) | (lo << 12) | (rs << 8) | 0x90 | rm


def a_dsp(rng):
    c = acond(rng)
    k = rng.randrange(9)
    rd, rn, rs, rm = (rng.choice(A_GPR) for _ in range(4))
    x, y = rng.getrandbits(1), rng.getrandbits(1)
    if k < 5:
        base = [0x01000080, 0x01200080, 0x012000A0, 0x01600080, 0x01400080][k]
        if k in (0, 1, 2):
            pass
        if k == 1:
            return (c << 28) | base | (y << 6) | (rd << 16) | (rn << 12) | (rs << 8) | rm
        if k == 2:
            return (c << 28) | base | (y << 6) | (rd << 16) | (rs << 8) | rm
        if k == 3:
            return (c << 28) | base | (y << 6) | (x << 5) | (rd << 16) | (rs << 8) | rm
        if k == 4:
            while rd == rn:
                rn = rng.choice(A_GPR)
            return (c << 28) | base | (y << 6) | (x << 5) | (rd << 16) | (rn << 12) | (rs << 8) | rm
        return (c << 28) | base | (y << 6) | (x << 5) | (rd << 16) | (rn << 12) | (rs << 8) | rm
    if k == 5:  # SMLAxy
        return (c << 28) | 0x01000080 | (y << 6) | (x << 5) | (rd << 16) | (rn << 12) | (rs << 8) | rm
    if k == 6:
        op = rng.choice([0x01000050, 0x01200050, 0x01400050, 0x01600050])
        return (c << 28) | op | (rn << 16) | (rd << 12) | rm
    if k == 7:
        return (c << 28) | 0x016F0F10 | (rd << 12) | rm
    op = rng.choice([0x01000050, 0x01200050, 0x01400050, 0x01600050])
    return (c << 28) | op | (rn << 16) | (rd << 12) | rm


def a_ldst(rng):
    c = acond(rng)
    rn = rng.choice(A_PTR)
    load = rng.getrandbits(1)
    byte = rng.getrandbits(1)
    pre = rng.getrandbits(1)
    up = rng.getrandbits(1)
    wb = 1 if (pre and rng.random() < 0.3) else 0
    rd = rng.choice(A_GPR)
    if wb or not pre:
        while rd == rn:
            rd = rng.choice(A_GPR)
    w = wb
    if rng.random() < 0.7:
        # Unicorn (QEMU) performs unaligned word accesses as-is: no ARMv5 rotate on LDR, no address
        # forcing on STR. Real ARM926 rotates/aligns (see unit tests), so keep word accesses aligned
        # here; only byte accesses may use odd offsets, and never together with base writeback.
        if byte and not wb and pre and rng.random() < 0.5:
            off = rng.randrange(256)
        else:
            off = rng.randrange(0, 64) * 4
        return (c << 28) | (0x04000000) | (pre << 24) | (up << 23) | (byte << 22) | (w << 21) | (load << 20) | \
               (rn << 16) | (rd << 12) | off
    typ = rng.choice([0, 1])
    amt = rng.randrange(0, 3) if typ == 0 else 1
    return (c << 28) | 0x06000000 | (pre << 24) | (up << 23) | (byte << 22) | (w << 21) | (load << 20) | \
           (rn << 16) | (rd << 12) | (amt << 7) | (typ << 5) | A_OFF


def a_ldst_half(rng):
    c = acond(rng)
    rn = rng.choice(A_PTR)
    kind = rng.choice(['ldrh', 'strh', 'ldrsb', 'ldrsh', 'ldrd', 'strd'])
    pre = rng.getrandbits(1)
    up = rng.getrandbits(1)
    wb = 1 if (pre and rng.random() < 0.3) else 0
    imm = rng.getrandbits(1)
    sh = {'ldrh': 1, 'strh': 1, 'ldrsb': 2, 'ldrsh': 3, 'ldrd': 2, 'strd': 3}[kind]
    load = 1 if kind in ('ldrh', 'ldrsb', 'ldrsh') else 0
    if kind in ('ldrd', 'strd'):
        rd = rng.choice([0, 2, 4, 6])
        if (wb or not pre) and rn in (rd, rd + 1):
            rd = 0
        off = rng.randrange(0, 16) * 8 if imm else 0
    else:
        rd = rng.choice(A_GPR)
        if wb or not pre:
            while rd == rn:
                rd = rng.choice(A_GPR)
        off = (rng.randrange(0, 128) * 2 if kind != 'ldrsb' else rng.randrange(0, 256)) if imm else 0
        if kind in ('ldrh', 'strh', 'ldrsh') and imm:
            off &= ~1
        if imm and (wb or not pre):
            off &= ~3
    w = wb
    word = (c << 28) | (pre << 24) | (up << 23) | (imm << 22) | (w << 21) | (load << 20) | (rn << 16) | (rd << 12) | \
        (sh << 5) | 0x90
    if imm:
        word |= ((off >> 4) << 8) | (off & 0xF)
    else:
        word |= A_OFF
    return word


def a_ldm(rng):
    c = acond(rng)
    rn = rng.choice(A_PTR)
    load = rng.getrandbits(1)
    p, u = rng.getrandbits(1), rng.getrandbits(1)
    w = rng.getrandbits(1)
    n = rng.randrange(1, 8)
    regs = rng.sample(A_LIST, n)
    lst = 0
    for r in regs:
        lst |= 1 << r
    return (c << 28) | 0x08000000 | (p << 24) | (u << 23) | (w << 21) | (load << 20) | (rn << 16) | lst


def a_swp(rng):
    c = acond(rng)
    rn = rng.choice(A_PTR)
    while True:
        rd, rm = rng.choice(A_GPR), rng.choice(A_GPR)
        if rd != rn and rm != rn:
            break
    b = rng.getrandbits(1)
    return (c << 28) | 0x01000090 | (b << 22) | (rn << 16) | (rd << 12) | rm


def a_psr(rng):
    c = acond(rng)
    k = rng.randrange(3)
    if k == 0:
        return (c << 28) | 0x010F0000 | (rng.choice(A_GPR) << 12)
    if k == 1:
        return (c << 28) | 0x0128F000 | rng.choice(A_GPR)
    return (c << 28) | 0x0328F000 | (rng.randrange(16) << 8) | rng.getrandbits(8)


def a_lit(rng):
    return (acond(rng) << 28) | 0x059F0000 | (rng.choice(A_GPR) << 12) | (rng.randrange(0, 16) * 4)


def a_branch(rng):
    return ('B', (acond(rng) << 28) | (0x0A000000 | (rng.getrandbits(1) << 24)))


ARM_GENS = [(a_dp, 30), (a_mul, 4), (a_mull, 5), (a_dsp, 10), (a_ldst, 14), (a_ldst_half, 12), (a_ldm, 8),
            (a_swp, 2), (a_psr, 4), (a_lit, 3), (a_branch, 4)]


def gen_arm(rng):
    n = rng.randrange(1, 25)
    words = []
    for i in range(n):
        g = rng.choices([g for g, _ in ARM_GENS], [w for _, w in ARM_GENS])[0]
        w = g(rng)
        if isinstance(w, tuple):  # forward branch to a later slot (or the end)
            j = rng.randrange(i + 1, n + 1)
            w = w[1] | ((j - i - 2) & 0xFFFFFF)
        words.append(w)
    regs = [rv(rng) for _ in range(16)]
    regs[A_OFF] = rng.randrange(0, 5) * 8
    regs[10] = MID
    regs[11] = MID + 0x100
    regs[13] = MID + 0x400
    code = b''.join(w.to_bytes(4, 'little') for w in words)
    return Case(False, code, regs[:15], 0x1F | (rng.getrandbits(5) << 27), rand_scratch(rng), n)


# ------------------------------------------------------------------------------------------------
# Thumb generator
# ------------------------------------------------------------------------------------------------
T_LOW = [0, 1, 2, 3, 4, 5]
T_ANY_SRC = [0, 1, 2, 3, 4, 5, 6, 7]
T_HI = [8, 9, 10, 11, 12, 14]
T_PTR = 6
T_OFF = 7


def t_shift(rng):
    return (rng.randrange(3) << 11) | (rng.randrange(32) << 6) | (rng.choice(T_ANY_SRC) << 3) | rng.choice(T_LOW)


def t_addsub(rng):
    i = rng.getrandbits(1)
    rn = rng.randrange(8) if i else rng.choice(T_ANY_SRC)
    return 0x1800 | (i << 10) | (rng.getrandbits(1) << 9) | (rn << 6) | (rng.choice(T_ANY_SRC) << 3) | rng.choice(T_LOW)


def t_imm8(rng):
    return 0x2000 | (rng.randrange(4) << 11) | (rng.choice(T_LOW) << 8) | rng.getrandbits(8)


def t_alu(rng):
    return 0x4000 | (rng.randrange(16) << 6) | (rng.choice(T_ANY_SRC) << 3) | rng.choice(T_LOW)


def t_hi(rng):
    op = rng.randrange(3)
    pool = T_LOW + T_HI
    rd = rng.choice(pool) if op == 1 else rng.choice([r for r in pool])
    rs = rng.choice(pool + [6, 7])
    return 0x4400 | (op << 8) | ((rd >> 3) << 7) | ((rs >> 3) << 6) | ((rs & 7) << 3) | (rd & 7)


def t_pcrel(rng):
    return 0x4800 | (rng.choice(T_LOW) << 8) | rng.randrange(8)


def t_ldst_reg(rng):
    op = rng.randrange(8)
    rd = rng.choice(T_LOW) if op in (3, 4, 5, 6, 7) else rng.choice(T_ANY_SRC)
    return 0x5000 | (op << 9) | (T_OFF << 6) | (T_PTR << 3) | rd


def t_ldst_imm(rng):
    k = rng.randrange(3)
    load = rng.getrandbits(1)
    rd = rng.choice(T_LOW) if load else rng.choice(T_ANY_SRC)
    if k == 0:
        return 0x6000 | (rng.getrandbits(1) << 12) | (load << 11) | (rng.randrange(32) << 6) | (T_PTR << 3) | rd
    if k == 1:
        return 0x8000 | (load << 11) | (rng.randrange(32) << 6) | (T_PTR << 3) | rd
    return 0x9000 | (load << 11) | (rd << 8) | rng.randrange(32)


def t_addr(rng):
    return 0xA000 | (rng.getrandbits(1) << 11) | (rng.choice(T_LOW) << 8) | rng.randrange(16)


def t_addsp(rng):
    return 0xB000 | (rng.getrandbits(1) << 7) | rng.randrange(16)


def t_pushpop(rng):
    lst = 0
    for r in rng.sample(T_LOW, rng.randrange(1, 4)):
        lst |= 1 << r
    if rng.getrandbits(1):
        return 0xB400 | lst | (rng.getrandbits(1) << 8)   # PUSH {..,LR}
    return 0xBC00 | lst                                     # POP (no PC)


def t_ldm(rng):
    lst = 0
    for r in rng.sample([0, 1, 2, 3, 4, 5, 7], rng.randrange(1, 5)):
        lst |= 1 << r
    load = rng.getrandbits(1)
    if load:
        lst &= ~(1 << T_OFF)
    if lst == 0:
        lst = 1
    return 0xC000 | (load << 11) | (T_PTR << 8) | lst


def t_branch(rng):
    return ('B', rng.randrange(3))


THUMB_GENS = [(t_shift, 10), (t_addsub, 8), (t_imm8, 10), (t_alu, 18), (t_hi, 8), (t_pcrel, 3), (t_ldst_reg, 10),
              (t_ldst_imm, 12), (t_addr, 3), (t_addsp, 2), (t_pushpop, 5), (t_ldm, 5), (t_branch, 4)]


def gen_thumb(rng):
    n = rng.randrange(1, 25)
    hws = []
    while len(hws) < n:
        i = len(hws)
        g = rng.choices([g for g, _ in THUMB_GENS], [w for _, w in THUMB_GENS])[0]
        w = g(rng)
        if isinstance(w, tuple):
            if w[1] == 2:
                if i + 2 > n:
                    continue
                hws.append(('BLH',))
                hws.append(('BLL',))
            else:
                hws.append(w)
            continue
        hws.append(w)
    n = len(hws)
    suffix = {i for i, h in enumerate(hws) if h == ('BLL',)}
    for i, h in enumerate(hws):
        if not isinstance(h, tuple) or h == ('BLL',):
            continue
        if h == ('BLH',):
            cands = [j for j in range(i + 2, n + 1) if j not in suffix]
            j = rng.choice(cands)
            off = 2 * j - 2 * i - 4
            hws[i] = 0xF000 | ((off >> 12) & 0x7FF)
            hws[i + 1] = 0xF800 | ((off >> 1) & 0x7FF)
        else:
            cands = [j for j in range(i + 1, n + 1) if j not in suffix]
            j = rng.choice(cands)
            if h[1] == 0:
                hws[i] = 0xE000 | ((j - i - 2) & 0x7FF)
            else:
                hws[i] = 0xD000 | (rng.randrange(0, 14) << 8) | ((j - i - 2) & 0xFF)
    if len(hws) % 2:
        hws.append(0x46C0)  # padding NOP (MOV r8,r8) so literal-pool reads stay deterministic
    regs = [rv(rng) for _ in range(16)]
    regs[T_OFF] = rng.randrange(0, 5) * 8
    regs[T_PTR] = MID
    regs[13] = MID + 0x400
    code = b''.join(w.to_bytes(2, 'little') for w in hws)
    return Case(True, code, regs[:15], 0x1F | (rng.getrandbits(5) << 27), rand_scratch(rng), len(hws))


def rand_scratch(rng):
    return bytes(rng.getrandbits(8) for _ in range(SCR_SIZE))


# ------------------------------------------------------------------------------------------------
# Execution
# ------------------------------------------------------------------------------------------------
def run_unicorn(case):
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB if case.thumb else UC_MODE_ARM)
    uc.ctl_set_cpu_model(UC_CPU_ARM_926)
    uc.mem_map(CODE_ADDR, 0x1000)
    uc.mem_map(SCR_ADDR, SCR_SIZE)
    uc.mem_write(CODE_ADDR, case.code)
    uc.mem_write(SCR_ADDR, case.scratch)
    uc.reg_write(UC_ARM_REG_CPSR, case.cpsr)  # first: switches the register bank
    for i in range(15):
        uc.reg_write(UREGS[i], case.regs[i])
    start = CODE_ADDR | (1 if case.thumb else 0)
    uc.emu_start(start, CODE_ADDR + len(case.code), count=case.count)
    regs = [uc.reg_read(UREGS[i]) for i in range(16)]
    cpsr = uc.reg_read(UC_ARM_REG_CPSR)
    return {'regs': regs, 'cpsr': cpsr, 'scratch': bytes(uc.mem_read(SCR_ADDR, SCR_SIZE))}


def spec_text(case):
    lines = ['mode ' + ('thumb' if case.thumb else 'arm'),
             'code_addr %x' % CODE_ADDR, 'scratch_addr %x' % SCR_ADDR, 'scratch_size %d' % SCR_SIZE,
             'code ' + case.code.hex(), 'scratch ' + case.scratch.hex(), 'cpsr %x' % case.cpsr,
             'count %d' % case.count, 'until %x' % (CODE_ADDR + len(case.code))]
    for i in range(15):
        lines.append('reg %d %x' % (i, case.regs[i]))
    lines.append('run')
    return '\n'.join(lines) + '\n'


def run_taurus(exe, cases):
    import json
    p = subprocess.run([exe, '-'], input=''.join(spec_text(c) for c in cases), capture_output=True, text=True)
    if p.returncode != 0:
        raise RuntimeError('taurus-cpu-test failed: ' + p.stderr)
    out = []
    for line in p.stdout.splitlines():
        d = json.loads(line)
        d['scratch'] = bytes.fromhex(d['scratch'])
        out.append(d)
    return out


def disasm(case):
    if Cs is None:
        return [w.hex() for w in [case.code]]
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB if case.thumb else CS_MODE_ARM)
    return ['%08x: %-10s %s' % (i.address, i.mnemonic, i.op_str) for i in md.disasm(case.code, CODE_ADDR)]


def report(idx, case, ours, ref):
    print('=== divergence in case %d (%s) ===' % (idx, 'thumb' if case.thumb else 'arm'))
    for l in disasm(case):
        print('   ', l)
    print('  count', case.count, 'code', case.code.hex(), 'cpsr_in %08x' % case.cpsr)
    print('  regs_in ', ' '.join('%08x' % r for r in case.regs))
    print('  regs_taurus', ' '.join('%08x' % r for r in ours['regs']), 'cpsr %08x' % ours['cpsr'])
    print('  regs_unicorn', ' '.join('%08x' % r for r in ref['regs']), 'cpsr %08x' % ref['cpsr'])
    if ours['scratch'] != ref['scratch']:
        diffs = [i for i in range(SCR_SIZE) if ours['scratch'][i] != ref['scratch'][i]]
        print('  scratch differs at', ['+%x' % (SCR_ADDR + d - MID) for d in diffs[:8]], 'count', len(diffs))


def compare(case, ours, ref):
    o_regs = ours['regs'][:]
    r_regs = ref['regs'][:]
    o_regs[15] &= ~1
    r_regs[15] &= ~1
    return o_regs == r_regs and ours['cpsr'] == ref['cpsr'] and ours['scratch'] == ref['scratch']


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--arm', type=int, default=1000)
    ap.add_argument('--thumb', type=int, default=1000)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--exe', default=os.path.join(os.path.dirname(__file__), '..', 'build', 'tests', 'taurus-cpu-test'))
    ap.add_argument('--batch', type=int, default=200)
    ap.add_argument('--max-report', type=int, default=5)
    args = ap.parse_args()
    rng = random.Random(args.seed)
    total = {'arm': 0, 'thumb': 0}
    bad = {'arm': 0, 'thumb': 0}
    reported = 0
    for kind, n, gen in (('arm', args.arm, gen_arm), ('thumb', args.thumb, gen_thumb)):
        done = 0
        while done < n:
            m = min(args.batch, n - done)
            cases = [gen(rng) for _ in range(m)]
            results = run_taurus(args.exe, cases)
            for i, (case, ours) in enumerate(zip(cases, results)):
                try:
                    ref = run_unicorn(case)
                except UcError as e:
                    print('unicorn error', e, disasm(case))
                    continue
                total[kind] += 1
                if not compare(case, ours, ref):
                    bad[kind] += 1
                    if reported < args.max_report:
                        report(done + i, case, ours, ref)
                        reported += 1
            done += m
    print('ARM: %d cases, %d divergences; Thumb: %d cases, %d divergences' %
          (total['arm'], bad['arm'], total['thumb'], bad['thumb']))
    return 1 if bad['arm'] or bad['thumb'] else 0


if __name__ == '__main__':
    sys.exit(main())
